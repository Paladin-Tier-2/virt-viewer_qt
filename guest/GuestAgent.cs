using System;
using System.Collections.Concurrent;
using System.ComponentModel;
using System.Diagnostics;
using System.IO;
using Microsoft.Win32.SafeHandles;
using System.Runtime.InteropServices;
using System.Threading;

namespace Win10Bridge
{
    public sealed class GuestAgent : IDisposable
    {
        private const string DevicePath = @"\\.\Global\org.local.touchpad.0";
        private const uint GenericRead = 0x80000000;
        private const uint GenericWrite = 0x40000000;
        private const uint OpenExisting = 3;
        private const uint FileFlagOverlapped = 0x40000000;
        private readonly BlockingCollection<byte[]> outgoing_ =
            new BlockingCollection<byte[]>(new ConcurrentQueue<byte[]>(), 4);
        private readonly object streamLock_ = new object();
        private readonly Thread readerThread_;
        private readonly Thread writerThread_;
        private FileStream activeStream_;
        private volatile bool stopping_;

        [DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)]
        private static extern SafeFileHandle CreateFile(
            string fileName, uint desiredAccess, uint shareMode,
            IntPtr securityAttributes, uint creationDisposition,
            uint flagsAndAttributes, IntPtr templateFile);

        public GuestAgent()
        {
            readerThread_ = new Thread(ReadLoop);
            readerThread_.IsBackground = true;
            readerThread_.Name = "virtio-serial-reader";
            writerThread_ = new Thread(WriteLoop);
            writerThread_.IsBackground = true;
            writerThread_.Name = "virtio-serial-writer";
        }

        public event Action<WireMessage> ClipboardReceived;

        public void Start()
        {
            readerThread_.Start();
            writerThread_.Start();
        }

        public void SendClipboard(WireMessage message)
        {
            byte[] frame;
            try
            {
                frame = Wire.Encode(message);
            }
            catch (ArgumentException error)
            {
                Trace.TraceWarning("Clipboard frame was rejected: " + error.Message);
                return;
            }

            if (GetActiveStream() == null)
            {
                Trace.TraceWarning("Clipboard update was not sent because the serial bridge is offline");
                return;
            }
            if (!outgoing_.TryAdd(frame))
            {
                Trace.TraceWarning("Clipboard update was not sent because the serial write queue is full");
            }
        }

        private void ReadLoop()
        {
            while (!stopping_)
            {
                FileStream stream = null;
                try
                {
                    stream = OpenDevice();
                    SetActiveStream(stream);
                    Trace.TraceInformation("Connected to " + DevicePath);
                    ReadFrames(stream);
                }
                catch (Win32Exception error)
                {
                    Trace.TraceError("Cannot open the virtio-serial device (Win32 error "
                                     + error.NativeErrorCode + "): " + error.Message);
                }
                catch (IOException error)
                {
                    Trace.TraceWarning("Virtio-serial connection ended: " + error.Message);
                }
                catch (InvalidDataException error)
                {
                    Trace.TraceError("Virtio-serial protocol error: " + error.Message);
                }
                catch (UnauthorizedAccessException error)
                {
                    Trace.TraceError("Cannot open the virtio-serial device: " + error.Message);
                }
                catch (ObjectDisposedException)
                {
                    if (!stopping_)
                    {
                        Trace.TraceWarning("Virtio-serial stream was closed unexpectedly");
                    }
                }
                catch (ArgumentException error)
                {
                    Trace.TraceError("Invalid clipboard message: " + error.Message);
                }
                finally
                {
                    CloseStream(stream);
                }

                if (!stopping_)
                {
                    Thread.Sleep(1000);
                }
            }
        }

        private static FileStream OpenDevice()
        {
            SafeFileHandle handle = CreateFile(
                DevicePath, GenericRead | GenericWrite,
                (uint)FileShare.ReadWrite, IntPtr.Zero, OpenExisting,
                FileFlagOverlapped, IntPtr.Zero);
            if (handle.IsInvalid)
            {
                int errorCode = Marshal.GetLastWin32Error();
                handle.Dispose();
                throw new Win32Exception(errorCode, "CreateFile failed for " + DevicePath);
            }

            return new FileStream(handle, FileAccess.ReadWrite, 65536, true);
        }

        private void ReadFrames(FileStream stream)
        {
            byte[] buffer = new byte[Wire.HeaderSize + Wire.MaxPngBytes];
            int buffered = 0;
            while (!stopping_)
            {
                if (buffered == buffer.Length)
                {
                    throw new InvalidDataException("A serial frame exceeded its maximum size");
                }

                IAsyncResult pendingRead = stream.BeginRead(
                    buffer, buffered, buffer.Length - buffered, null, null);
                int count = stream.EndRead(pendingRead);
                if (count == 0)
                {
                    return;
                }
                buffered += count;

                int consumed = 0;
                while (consumed < buffered)
                {
                    WireMessage message;
                    int frameLength;
                    DecodeStatus status = Wire.TryDecode(
                        buffer, consumed, buffered - consumed, out message, out frameLength);
                    if (status == DecodeStatus.NeedMoreData)
                    {
                        break;
                    }
                    if (status == DecodeStatus.Invalid)
                    {
                        throw new InvalidDataException("The host sent an invalid VQT1 frame");
                    }

                    HandleMessage(message);
                    consumed += frameLength;
                }

                if (consumed != 0)
                {
                    buffered -= consumed;
                    Buffer.BlockCopy(buffer, consumed, buffer, 0, buffered);
                }
            }
        }

        private void HandleMessage(WireMessage message)
        {
            if (message.Type == WireMessageType.ClipboardTextUtf8
                || message.Type == WireMessageType.ClipboardImagePng)
            {
                Action<WireMessage> handler = ClipboardReceived;
                if (handler != null)
                {
                    handler(message);
                }
                return;
            }

            throw new InvalidDataException("The host sent an unsupported VQT1 message");
        }

        private void WriteLoop()
        {
            while (!stopping_)
            {
                byte[] frame;
                try
                {
                    frame = outgoing_.Take();
                }
                catch (InvalidOperationException)
                {
                    return;
                }

                FileStream stream = GetActiveStream();
                if (stream == null)
                {
                    continue;
                }

                try
                {
                    lock (streamLock_)
                    {
                        if (stream == activeStream_)
                        {
                            stream.Write(frame, 0, frame.Length);
                            stream.Flush();
                        }
                    }
                }
                catch (IOException error)
                {
                    Trace.TraceWarning("Could not write to virtio-serial: " + error.Message);
                    CloseStream(stream);
                }
            }
        }

        private FileStream GetActiveStream()
        {
            lock (streamLock_)
            {
                return activeStream_;
            }
        }

        private void SetActiveStream(FileStream stream)
        {
            lock (streamLock_)
            {
                activeStream_ = stream;
            }
        }

        private void CloseStream(FileStream stream)
        {
            if (stream == null)
            {
                return;
            }
            lock (streamLock_)
            {
                if (stream == activeStream_)
                {
                    activeStream_ = null;
                }
                stream.Dispose();
            }
        }

        public void Dispose()
        {
            stopping_ = true;
            outgoing_.CompleteAdding();
            CloseStream(GetActiveStream());
            if (readerThread_.IsAlive)
            {
                readerThread_.Join(1000);
            }
            if (writerThread_.IsAlive)
            {
                writerThread_.Join(1000);
            }
            outgoing_.Dispose();
        }
    }
}
