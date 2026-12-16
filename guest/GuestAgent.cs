using System;
using System.Collections.Concurrent;
using System.ComponentModel;
using System.Diagnostics;
using System.IO;
using System.Runtime.InteropServices;
using System.Threading;

namespace Win10Bridge
{
    public sealed class GuestAgent : IDisposable
    {
        private const string DevicePath = @"\\.\Global\org.local.touchpad.0";
        private readonly BlockingCollection<byte[]> outgoing_ =
            new BlockingCollection<byte[]>(new ConcurrentQueue<byte[]>(), 4);
        private readonly object streamLock_ = new object();
        private readonly object gestureLock_ = new object();
        private readonly TouchModel touchModel_ = new TouchModel();
        private readonly Thread readerThread_;
        private readonly Thread writerThread_;
        private readonly Timer watchdog_;
        private FileStream activeStream_;
        private long lastGestureTicks_;
        private uint frameId_;
        private bool ignoredUpdateLogged_;
        private volatile bool stopping_;

        public GuestAgent()
        {
            readerThread_ = new Thread(ReadLoop);
            readerThread_.IsBackground = true;
            readerThread_.Name = "virtio-serial-reader";
            writerThread_ = new Thread(WriteLoop);
            writerThread_.IsBackground = true;
            writerThread_.Name = "virtio-serial-writer";
            watchdog_ = new Timer(CheckWatchdog, null, 50, 50);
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
                    stream = new FileStream(DevicePath, FileMode.Open, FileAccess.ReadWrite,
                                            FileShare.ReadWrite, 65536,
                                            FileOptions.Asynchronous);
                    SetActiveStream(stream);
                    Trace.TraceInformation("Connected to " + DevicePath);
                    ReadFrames(stream);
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
                    Trace.TraceError("Invalid gesture or screen geometry: " + error.Message);
                }
                finally
                {
                    CloseStream(stream);
                    CancelActiveGesture();
                }

                if (!stopping_)
                {
                    Thread.Sleep(1000);
                }
            }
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
            if (message.Type == WireMessageType.TouchGesture)
            {
                lock (gestureLock_)
                {
                    lastGestureTicks_ = Stopwatch.GetTimestamp();
                    ApplyGesture(message);
                }
                return;
            }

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

        private void ApplyGesture(WireMessage message)
        {
            if (message.Phase == GesturePhase.Begin)
            {
                if (touchModel_.Active)
                {
                    Trace.TraceWarning("A new gesture replaced an active gesture");
                    CancelActiveGestureLocked();
                }

                ScreenRect screen = GetVirtualScreen();
                float anchorX = screen.X
                    + ClampUnit(message.DeltaX) * (screen.Width - 1);
                float anchorY = screen.Y
                    + ClampUnit(message.DeltaY) * (screen.Height - 1);
                TouchPair contacts = touchModel_.Begin(anchorX, anchorY, screen);
                ignoredUpdateLogged_ = false;
                if (!Inject(contacts, TouchInjector.DownFlags))
                {
                    ReleaseAfterInjectionFailure();
                }
                return;
            }

            if (!touchModel_.Active)
            {
                if (message.Phase == GesturePhase.Update && !ignoredUpdateLogged_)
                {
                    Trace.TraceWarning("Ignored a gesture update without an active gesture");
                    ignoredUpdateLogged_ = true;
                }
                return;
            }

            if (message.Phase == GesturePhase.Update)
            {
                ScreenRect screen = GetVirtualScreen();
                TouchPair contacts = touchModel_.Update(
                    message.DeltaX, message.DeltaY, message.Scale, screen);
                if (!Inject(contacts, TouchInjector.UpdateFlags))
                {
                    ReleaseAfterInjectionFailure();
                }
                return;
            }

            ignoredUpdateLogged_ = false;
            TouchPair finalContacts = message.Phase == GesturePhase.End
                ? touchModel_.End()
                : touchModel_.Cancel();
            Inject(finalContacts, TouchInjector.UpFlags);
        }

        private void CheckWatchdog(object state)
        {
            lock (gestureLock_)
            {
                if (!touchModel_.Active)
                {
                    return;
                }

                long elapsedTicks = Stopwatch.GetTimestamp() - lastGestureTicks_;
                if (elapsedTicks * 1000L / Stopwatch.Frequency >= 250L)
                {
                    Trace.TraceWarning("Touch gesture timed out; releasing injected contacts");
                    CancelActiveGestureLocked();
                }
            }
        }

        private void CancelActiveGesture()
        {
            lock (gestureLock_)
            {
                CancelActiveGestureLocked();
            }
        }

        private void CancelActiveGestureLocked()
        {
            if (!touchModel_.Active)
            {
                return;
            }
            TouchPair contacts = touchModel_.Cancel();
            Inject(contacts, TouchInjector.UpFlags);
        }

        private void ReleaseAfterInjectionFailure()
        {
            if (touchModel_.Active)
            {
                TouchPair contacts = touchModel_.Cancel();
                Inject(contacts, TouchInjector.UpFlags);
            }
        }

        private bool Inject(TouchPair contacts, uint flags)
        {
            if (TouchInjector.Inject(contacts, flags, ++frameId_))
            {
                return true;
            }
            var error = new Win32Exception(Marshal.GetLastWin32Error());
            Trace.TraceError("InjectTouchInput failed: " + error.Message);
            return false;
        }

        private static ScreenRect GetVirtualScreen()
        {
            int x = TouchInjector.GetSystemMetrics(76);
            int y = TouchInjector.GetSystemMetrics(77);
            int width = TouchInjector.GetSystemMetrics(78);
            int height = TouchInjector.GetSystemMetrics(79);
            return new ScreenRect(x, y, width, height);
        }

        private static float ClampUnit(float value)
        {
            return Math.Max(0.0f, Math.Min(1.0f, value));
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
            watchdog_.Dispose();
            outgoing_.CompleteAdding();
            CloseStream(GetActiveStream());
            CancelActiveGesture();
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

    internal static class TouchInjector
    {
        private const uint PointerTypeTouch = 2;
        private const uint PointerFlagInRange = 0x00000002;
        private const uint PointerFlagInContact = 0x00000004;
        private const uint PointerFlagDown = 0x00010000;
        private const uint PointerFlagUpdate = 0x00020000;
        private const uint PointerFlagUp = 0x00040000;
        private const uint TouchMaskContactArea = 0x00000001;
        private const uint TouchMaskOrientation = 0x00000002;
        private const uint TouchMaskPressure = 0x00000004;
        private const uint TouchFeedbackNone = 0x00000003;

        internal const uint DownFlags =
            PointerFlagDown | PointerFlagInRange | PointerFlagInContact;
        internal const uint UpdateFlags =
            PointerFlagUpdate | PointerFlagInRange | PointerFlagInContact;
        internal const uint UpFlags = PointerFlagUp | PointerFlagInRange;

        [StructLayout(LayoutKind.Sequential)]
        private struct Point
        {
            public int X;
            public int Y;
        }

        [StructLayout(LayoutKind.Sequential)]
        private struct Rect
        {
            public int Left;
            public int Top;
            public int Right;
            public int Bottom;
        }

        [StructLayout(LayoutKind.Sequential)]
        private struct PointerInfo
        {
            public uint PointerType;
            public uint PointerId;
            public uint FrameId;
            public uint PointerFlags;
            public IntPtr SourceDevice;
            public IntPtr HwndTarget;
            public Point PixelLocation;
            public Point HimetricLocation;
            public Point PixelLocationRaw;
            public Point HimetricLocationRaw;
            public uint Time;
            public uint HistoryCount;
            public int InputData;
            public uint KeyStates;
            public ulong PerformanceCount;
            public uint ButtonChangeType;
        }

        [StructLayout(LayoutKind.Sequential)]
        private struct PointerTouchInfo
        {
            public PointerInfo PointerInfo;
            public uint TouchFlags;
            public uint TouchMask;
            public Rect Contact;
            public Rect ContactRaw;
            public uint Orientation;
            public uint Pressure;
        }

        [DllImport("user32.dll", SetLastError = true)]
        private static extern bool InitializeTouchInjection(uint maxCount, uint feedbackMode);

        [DllImport("user32.dll", SetLastError = true)]
        private static extern bool InjectTouchInput(uint count, PointerTouchInfo[] contacts);

        [DllImport("user32.dll", SetLastError = true)]
        private static extern bool SetProcessDpiAwarenessContext(IntPtr dpiContext);

        [DllImport("user32.dll")]
        internal static extern int GetSystemMetrics(int index);

        internal static void Initialize()
        {
            if (!SetProcessDpiAwarenessContext(new IntPtr(-4)))
            {
                int error = Marshal.GetLastWin32Error();
                if (error != 5)
                {
                    Trace.TraceWarning("Could not enable per-monitor DPI awareness: "
                                       + new Win32Exception(error).Message);
                }
            }
            if (!InitializeTouchInjection(2, TouchFeedbackNone))
            {
                throw new Win32Exception(Marshal.GetLastWin32Error(),
                                         "InitializeTouchInjection failed");
            }
        }

        internal static bool Inject(TouchPair pair, uint flags, uint frameId)
        {
            var contacts = new PointerTouchInfo[2];
            contacts[0] = CreateContact(pair.First, 1, flags, frameId);
            contacts[1] = CreateContact(pair.Second, 2, flags, frameId);
            return InjectTouchInput(2, contacts);
        }

        private static PointerTouchInfo CreateContact(
            TouchPoint point, uint pointerId, uint flags, uint frameId)
        {
            const int contactRadius = 4;
            var pixel = new Point { X = point.X, Y = point.Y };
            var contact = new Rect
            {
                Left = point.X - contactRadius,
                Top = point.Y - contactRadius,
                Right = point.X + contactRadius,
                Bottom = point.Y + contactRadius
            };
            return new PointerTouchInfo
            {
                PointerInfo = new PointerInfo
                {
                    PointerType = PointerTypeTouch,
                    PointerId = pointerId,
                    FrameId = frameId,
                    PointerFlags = flags,
                    PixelLocation = pixel,
                    PixelLocationRaw = pixel
                },
                TouchMask = TouchMaskContactArea | TouchMaskOrientation | TouchMaskPressure,
                Contact = contact,
                ContactRaw = contact,
                Orientation = 90,
                Pressure = 32000
            };
        }
    }
}
