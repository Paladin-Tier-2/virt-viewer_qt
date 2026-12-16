using System;
using System.Diagnostics;
using System.Drawing;
using System.Drawing.Imaging;
using System.IO;
using System.Runtime.InteropServices;
using System.Security.Cryptography;
using System.Text;
using System.Windows.Forms;

namespace Win10Bridge
{
    internal sealed class ClipboardSync : Control
    {
        private const int WmClipboardUpdate = 0x031d;
        private static readonly IntPtr HwndMessage = new IntPtr(-3);
        private readonly Action<WireMessage> send_;
        private readonly Timer retryTimer_;
        private byte[] lastReceivedDigest_;

        [DllImport("user32.dll", SetLastError = true)]
        private static extern bool AddClipboardFormatListener(IntPtr hwnd);

        [DllImport("user32.dll", SetLastError = true)]
        private static extern bool RemoveClipboardFormatListener(IntPtr hwnd);

        internal ClipboardSync(Action<WireMessage> send)
        {
            send_ = send;
            retryTimer_ = new Timer();
            retryTimer_.Interval = 75;
            retryTimer_.Tick += delegate
            {
                retryTimer_.Stop();
                SendCurrentClipboard();
            };
            CreateControl();
            if (!AddClipboardFormatListener(Handle))
            {
                throw new System.ComponentModel.Win32Exception(
                    Marshal.GetLastWin32Error(), "AddClipboardFormatListener failed");
            }
        }

        protected override CreateParams CreateParams
        {
            get
            {
                CreateParams parameters = base.CreateParams;
                parameters.Parent = HwndMessage;
                return parameters;
            }
        }

        internal void ApplyFromHost(WireMessage message)
        {
            if (IsDisposed)
            {
                return;
            }
            if (InvokeRequired)
            {
                try
                {
                    BeginInvoke((MethodInvoker)delegate { ApplyFromHost(message); });
                }
                catch (InvalidOperationException error)
                {
                    Trace.TraceWarning("Could not apply host clipboard update: "
                                       + error.Message);
                }
                return;
            }

            if (message.Type == WireMessageType.ClipboardTextUtf8)
            {
                // WinForms Clipboard.SetText rejects null and empty strings.
                if (String.IsNullOrEmpty(message.Text))
                {
                    lastReceivedDigest_ = null;
                    return;
                }
                byte[] text = Encoding.UTF8.GetBytes(message.Text);
                lastReceivedDigest_ = DigestText(text);
                try
                {
                    Clipboard.SetText(message.Text, TextDataFormat.UnicodeText);
                }
                catch (ExternalException error)
                {
                    lastReceivedDigest_ = null;
                    Trace.TraceWarning("Could not set guest clipboard text: " + error.Message);
                }
                return;
            }

            if (message.Type == WireMessageType.ClipboardImagePng)
            {
                try
                {
                    using (var stream = new MemoryStream(message.ImagePng, false))
                    using (var decoded = Image.FromStream(stream))
                    {
                        if (!ImageWithinLimit(decoded.Width, decoded.Height))
                        {
                            Trace.TraceWarning("Host clipboard image dimensions exceed the supported limit");
                            return;
                        }
                        using (var bitmap = new Bitmap(decoded))
                        {
                            lastReceivedDigest_ = DigestImage(bitmap);
                            Clipboard.SetImage(bitmap);
                        }
                    }
                }
                catch (ArgumentException error)
                {
                    Trace.TraceWarning("Host clipboard image was not a supported PNG: "
                                       + error.Message);
                }
                catch (ExternalException error)
                {
                    lastReceivedDigest_ = null;
                    Trace.TraceWarning("Could not set guest clipboard image: " + error.Message);
                }
                catch (OutOfMemoryException error)
                {
                    lastReceivedDigest_ = null;
                    Trace.TraceWarning("Could not decode host clipboard PNG: " + error.Message);
                }
            }
        }

        protected override void WndProc(ref Message message)
        {
            if (message.Msg == WmClipboardUpdate)
            {
                SendCurrentClipboard();
            }
            base.WndProc(ref message);
        }

        private void SendCurrentClipboard()
        {
            try
            {
                if (Clipboard.ContainsImage())
                {
                    using (Image image = Clipboard.GetImage())
                    {
                        if (image == null)
                        {
                            lastReceivedDigest_ = null;
                            return;
                        }
                        if (!ImageWithinLimit(image.Width, image.Height))
                        {
                            Trace.TraceWarning("Guest clipboard image dimensions exceed the supported limit");
                            lastReceivedDigest_ = null;
                            return;
                        }
                        using (var bitmap = new Bitmap(image))
                        {
                            byte[] digest = DigestImage(bitmap);
                            if (SameDigest(digest, lastReceivedDigest_))
                            {
                                return;
                            }
                            lastReceivedDigest_ = null;

                            using (var stream = new MemoryStream())
                            {
                                bitmap.Save(stream, ImageFormat.Png);
                                byte[] png = stream.ToArray();
                                if (png.Length > Wire.MaxPngBytes)
                                {
                                    Trace.TraceWarning("Guest clipboard image exceeds the VQT1 size limit");
                                    lastReceivedDigest_ = null;
                                    return;
                                }
                                send_(WireMessage.ClipboardImage(png));
                            }
                        }
                    }
                    return;
                }

                if (Clipboard.ContainsText(TextDataFormat.UnicodeText))
                {
                    string text = Clipboard.GetText(TextDataFormat.UnicodeText);
                    if (String.IsNullOrEmpty(text))
                    {
                        lastReceivedDigest_ = null;
                        return;
                    }
                    byte[] bytes = Encoding.UTF8.GetBytes(text);
                    if (bytes.Length > Wire.MaxTextBytes)
                    {
                        Trace.TraceWarning("Guest clipboard text exceeds the VQT1 size limit");
                        lastReceivedDigest_ = null;
                        return;
                    }
                    byte[] digest = DigestText(bytes);
                    if (SameDigest(digest, lastReceivedDigest_))
                    {
                        return;
                    }
                    lastReceivedDigest_ = null;
                    send_(WireMessage.ClipboardText(text));
                    return;
                }

                lastReceivedDigest_ = null;
            }
            catch (ExternalException error)
            {
                Trace.TraceWarning("Clipboard is temporarily unavailable: " + error.Message);
                retryTimer_.Start();
            }
            catch (ArgumentException error)
            {
                Trace.TraceWarning("Unsupported guest clipboard content: " + error.Message);
                lastReceivedDigest_ = null;
            }
        }

        private static byte[] DigestText(byte[] text)
        {
            using (SHA256 hash = SHA256.Create())
            using (var input = new MemoryStream())
            {
                input.WriteByte((byte)'T');
                input.Write(text, 0, text.Length);
                return hash.ComputeHash(input.ToArray());
            }
        }

        private static bool ImageWithinLimit(int width, int height)
        {
            return width > 0 && height > 0
                && (long)width * height <= Wire.MaxImagePixels;
        }

        private static byte[] DigestImage(Bitmap source)
        {
            using (var bitmap = new Bitmap(source.Width, source.Height,
                                           PixelFormat.Format32bppArgb))
            using (Graphics graphics = Graphics.FromImage(bitmap))
            {
                graphics.DrawImageUnscaled(source, 0, 0);
                Rectangle bounds = new Rectangle(0, 0, bitmap.Width, bitmap.Height);
                BitmapData data = bitmap.LockBits(bounds, ImageLockMode.ReadOnly,
                                                  PixelFormat.Format32bppArgb);
                try
                {
                    using (SHA256 hash = SHA256.Create())
                    {
                        byte[] marker = new byte[] { (byte)'I' };
                        hash.TransformBlock(marker, 0, marker.Length, marker, 0);
                        AddDimension(hash, bitmap.Width);
                        AddDimension(hash, bitmap.Height);
                        byte[] row = new byte[bitmap.Width * 4];
                        for (int y = 0; y < bitmap.Height; ++y)
                        {
                            int rowOffset = data.Stride >= 0
                                ? y * data.Stride
                                : (bitmap.Height - 1 - y) * data.Stride;
                            Marshal.Copy(IntPtr.Add(data.Scan0, rowOffset), row, 0, row.Length);
                            for (int x = 0; x < row.Length; x += 4)
                            {
                                byte blue = row[x];
                                row[x] = row[x + 2];
                                row[x + 2] = blue;
                            }
                            hash.TransformBlock(row, 0, row.Length, row, 0);
                        }
                        hash.TransformFinalBlock(new byte[0], 0, 0);
                        return hash.Hash;
                    }
                }
                finally
                {
                    bitmap.UnlockBits(data);
                }
            }
        }

        private static void AddDimension(HashAlgorithm hash, int value)
        {
            byte[] bytes = BitConverter.GetBytes(value);
            if (!BitConverter.IsLittleEndian)
            {
                Array.Reverse(bytes);
            }
            hash.TransformBlock(bytes, 0, bytes.Length, bytes, 0);
        }

        private static bool SameDigest(byte[] first, byte[] second)
        {
            if (first == null || second == null || first.Length != second.Length)
            {
                return false;
            }
            int difference = 0;
            for (int index = 0; index < first.Length; ++index)
            {
                difference |= first[index] ^ second[index];
            }
            return difference == 0;
        }

        protected override void Dispose(bool disposing)
        {
            if (disposing)
            {
                retryTimer_.Stop();
                retryTimer_.Dispose();
                if (IsHandleCreated)
                {
                    RemoveClipboardFormatListener(Handle);
                }
            }
            base.Dispose(disposing);
        }
    }
}
