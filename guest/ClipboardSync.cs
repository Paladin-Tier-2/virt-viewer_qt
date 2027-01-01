using System;
using System.Diagnostics;
using System.Drawing;
using System.Drawing.Drawing2D;
using System.Drawing.Imaging;
using System.IO;
using System.Runtime.InteropServices;
using System.Security.Cryptography;
using System.Text;
using System.Threading;
using System.Windows.Forms;

namespace Win10Bridge
{
    internal sealed class ClipboardSync : Control
    {
        private const int WmRenderFormat = 0x0305;
        private const int WmRenderAllFormats = 0x0306;
        private const int WmDestroyClipboard = 0x0307;
        private const int WmClipboardUpdate = 0x031d;
        private const uint CfBitmap = 2;
        private const uint CfDib = 8;
        private const uint CfUnicodeText = 13;
        private const uint GmemMoveable = 0x0002;
        private const int HostFetchTimeoutMs = 2500;
        private const int GuestOfferCoalesceMs = 15;
        private const int MaxOfferRetries = 5;
        private static readonly IntPtr HwndMessage = new IntPtr(-3);

        private readonly Func<WireMessage, bool> send_;
        private readonly uint cfPng_;
        private readonly uint cfHtml_;
        private readonly uint features_;
        private readonly System.Windows.Forms.Timer legacyRetryTimer_;
        private readonly System.Windows.Forms.Timer offerRetryTimer_;
        private readonly System.Windows.Forms.Timer guestOfferTimer_;

        private readonly object pendingLock_ = new object();
        private readonly ManualResetEventSlim pendingEvent_ = new ManualResetEventSlim(false);
        private bool disposed_;
        private bool pendingActive_;
        private uint pendingGen_;
        private byte pendingFormat_;
        private WireDataStatus pendingStatus_;
        private byte[] pendingData_;

        private volatile bool peerLazy_;
        private volatile byte peerFormats_ = Wire.LegacyFormats;
        private uint guestGeneration_;
        private byte guestFormats_;
        private uint lastGuestSequence_;
        private bool hasHostOffer_;
        private uint hostGeneration_;
        private byte hostFormats_;
        private string hostCachedText_;
        private byte[] hostCachedPng_;
        private bool hostTextFailed_;
        private bool hostPngFailed_;
        private bool hostHtmlFailed_;

        private bool hasPendingOffer_;
        private uint pendingOfferGen_;
        private byte pendingOfferFormats_;
        private int pendingOfferRetries_;

        private byte[] lastReceivedDigest_;

        [DllImport("user32.dll", SetLastError = true)]
        private static extern bool AddClipboardFormatListener(IntPtr hwnd);

        [DllImport("user32.dll", SetLastError = true)]
        private static extern bool RemoveClipboardFormatListener(IntPtr hwnd);

        [DllImport("user32.dll", SetLastError = true)]
        private static extern bool OpenClipboard(IntPtr hwnd);

        [DllImport("user32.dll", SetLastError = true)]
        private static extern bool CloseClipboard();

        [DllImport("user32.dll", SetLastError = true)]
        private static extern bool EmptyClipboard();

        [DllImport("user32.dll")]
        private static extern IntPtr GetClipboardOwner();

        [DllImport("user32.dll")]
        private static extern uint GetClipboardSequenceNumber();

        [DllImport("user32.dll", SetLastError = true)]
        private static extern IntPtr SetClipboardData(uint format, IntPtr hMem);

        [DllImport("user32.dll", SetLastError = true)]
        private static extern IntPtr GetClipboardData(uint format);

        [DllImport("user32.dll")]
        private static extern bool IsClipboardFormatAvailable(uint format);

        [DllImport("user32.dll", CharSet = CharSet.Unicode, SetLastError = true)]
        private static extern uint RegisterClipboardFormat(string name);

        [DllImport("kernel32.dll", SetLastError = true)]
        private static extern IntPtr GlobalAlloc(uint flags, UIntPtr bytes);

        [DllImport("kernel32.dll", SetLastError = true)]
        private static extern IntPtr GlobalLock(IntPtr hMem);

        [DllImport("kernel32.dll", SetLastError = true)]
        private static extern bool GlobalUnlock(IntPtr hMem);

        [DllImport("kernel32.dll", SetLastError = true)]
        private static extern UIntPtr GlobalSize(IntPtr hMem);

        [DllImport("kernel32.dll", SetLastError = true)]
        private static extern IntPtr GlobalFree(IntPtr hMem);

        internal ClipboardSync(Func<WireMessage, bool> send)
        {
            send_ = send;
            cfPng_ = RegisterClipboardFormat("PNG");
            cfHtml_ = RegisterClipboardFormat("HTML Format");
            features_ = Wire.FeatureLazy | (cfHtml_ != 0 ? Wire.FeatureHtml : 0u);

            legacyRetryTimer_ = new System.Windows.Forms.Timer();
            legacyRetryTimer_.Interval = 75;
            legacyRetryTimer_.Tick += delegate
            {
                legacyRetryTimer_.Stop();
                SendCurrentClipboardLegacy();
            };

            offerRetryTimer_ = new System.Windows.Forms.Timer();
            offerRetryTimer_.Interval = 50;
            offerRetryTimer_.Tick += delegate
            {
                offerRetryTimer_.Stop();
                RetryPendingHostOffer();
            };

            guestOfferTimer_ = new System.Windows.Forms.Timer();
            guestOfferTimer_.Interval = GuestOfferCoalesceMs;
            guestOfferTimer_.Tick += delegate
            {
                guestOfferTimer_.Stop();
                PublishGuestOffer();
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

        internal void OnTransportConnected()
        {
            peerLazy_ = false;
            peerFormats_ = Wire.LegacyFormats;
            CancelPendingFetch();
            send_(WireMessage.ClipboardCaps(features_, false));
        }

        internal void OnTransportDisconnected()
        {
            peerLazy_ = false;
            peerFormats_ = Wire.LegacyFormats;
            CancelPendingFetch();
            if (IsDisposed || !IsHandleCreated)
            {
                return;
            }
            try
            {
                BeginInvoke((MethodInvoker)delegate
                {
                    pendingOfferRetries_ = 0;
                    ReleaseOwnedClipboard();
                });
            }
            catch (InvalidOperationException)
            {
            }
        }

        internal void ApplyFromHost(WireMessage message)
        {
            if (IsDisposed)
            {
                return;
            }

            // Wake a blocked WM_RENDERFORMAT directly from the reader thread.
            if (message.Type == WireMessageType.ClipboardData)
            {
                CompletePendingFetch(message);
                return;
            }

            if (message.Type == WireMessageType.ClipboardCaps)
            {
                peerLazy_ = (message.Features & Wire.FeatureLazy) != 0;
                peerFormats_ = peerLazy_ && (message.Features & features_ & Wire.FeatureHtml) != 0
                    ? Wire.FormatMask : Wire.LegacyFormats;
                if (!message.Ack)
                {
                    send_(WireMessage.ClipboardCaps(features_, true));
                    CancelPendingFetch();
                    if (IsHandleCreated)
                    {
                        try
                        {
                            BeginInvoke((MethodInvoker)delegate
                            {
                                pendingOfferRetries_ = 0;
                                ReleaseOwnedClipboard();
                            });
                        }
                        catch (InvalidOperationException)
                        {
                        }
                    }
                }
                return;
            }

            if (InvokeRequired)
            {
                if (message.Type == WireMessageType.ClipboardOffer)
                {
                    // The UI thread may be blocked rendering the previous selection.
                    CancelPendingFetch();
                }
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

            if (message.Type == WireMessageType.ClipboardOffer)
            {
                peerLazy_ = true;
                pendingOfferRetries_ = 0;
                ApplyHostOffer(message.Generation, (byte)(message.Formats & peerFormats_));
                return;
            }

            if (message.Type == WireMessageType.ClipboardRequest)
            {
                peerLazy_ = true;
                HandleHostRequest(message.Generation, message.Formats);
                return;
            }

            ApplyLegacyFromHost(message);
        }

        protected override void WndProc(ref Message message)
        {
            if (message.Msg == WmClipboardUpdate)
            {
                HandleGuestClipboardUpdate();
            }
            else if (message.Msg == WmDestroyClipboard)
            {
                ClearHostOwnership();
            }
            else if (message.Msg == WmRenderFormat)
            {
                RenderHostFormat((uint)message.WParam.ToInt64());
                return;
            }
            else if (message.Msg == WmRenderAllFormats)
            {
                ClearHostOwnership();
                return;
            }
            base.WndProc(ref message);
        }

        private void HandleGuestClipboardUpdate()
        {
            if (GetClipboardOwner() == Handle)
            {
                return;
            }

            ClearHostOwnership();
            hasPendingOffer_ = false;
            offerRetryTimer_.Stop();

            if (!peerLazy_)
            {
                SendCurrentClipboardLegacy();
                return;
            }

            // Coalesce back-to-back OLE SetClipboard + FlushClipboard bursts into one offer.
            guestOfferTimer_.Stop();
            guestOfferTimer_.Start();
        }

        private void PublishGuestOffer()
        {
            if (!peerLazy_ || GetClipboardOwner() == Handle)
            {
                return;
            }
            uint sequence = GetClipboardSequenceNumber();
            if (sequence != 0 && sequence == lastGuestSequence_)
            {
                return;
            }
            lastGuestSequence_ = sequence;

            byte formats = 0;
            if ((peerFormats_ & Wire.FormatHtml) != 0 && IsClipboardFormatAvailable(cfHtml_))
            {
                formats |= Wire.FormatHtml;
            }
            if (IsClipboardFormatAvailable(CfUnicodeText))
            {
                formats |= Wire.FormatText;
            }
            if ((cfPng_ != 0 && IsClipboardFormatAvailable(cfPng_))
                || IsClipboardFormatAvailable(CfDib)
                || IsClipboardFormatAvailable(CfBitmap))
            {
                formats |= Wire.FormatImagePng;
            }

            ++guestGeneration_;
            guestFormats_ = formats;
            send_(WireMessage.ClipboardOffer(guestGeneration_, formats));
        }

        private void ReleaseOwnedClipboard()
        {
            guestOfferTimer_.Stop();
            hasPendingOffer_ = false;
            offerRetryTimer_.Stop();
            ClearHostOwnership();

            if (GetClipboardOwner() != Handle)
            {
                return;
            }
            // OpenClipboard(NULL) + EmptyClipboard() clears delayed formats and sets owner to NULL.
            if (!OpenClipboard(IntPtr.Zero))
            {
                if (pendingOfferRetries_ < MaxOfferRetries)
                {
                    hasPendingOffer_ = true;
                    pendingOfferGen_ = 0;
                    pendingOfferFormats_ = 0;
                    ++pendingOfferRetries_;
                    offerRetryTimer_.Start();
                }
                return;
            }
            try
            {
                EmptyClipboard();
                // Suppress the WM_CLIPBOARDUPDATE fired with NULL owner after EmptyClipboard.
                lastGuestSequence_ = GetClipboardSequenceNumber();
            }
            finally
            {
                CloseClipboard();
            }
        }

        private void ApplyHostOffer(uint generation, byte formats)
        {
            guestOfferTimer_.Stop();
            hasPendingOffer_ = false;
            offerRetryTimer_.Stop();
            CancelPendingFetch();

            if (formats == 0)
            {
                ReleaseOwnedClipboard();
                return;
            }

            if (!OpenClipboard(Handle))
            {
                if (pendingOfferRetries_ < MaxOfferRetries)
                {
                    hasPendingOffer_ = true;
                    pendingOfferGen_ = generation;
                    pendingOfferFormats_ = formats;
                    ++pendingOfferRetries_;
                    offerRetryTimer_.Start();
                }
                else
                {
                    Trace.TraceWarning("Could not open Windows clipboard for host offer");
                }
                return;
            }

            try
            {
                // EmptyClipboard synchronously delivers WM_DESTROYCLIPBOARD to Handle.
                EmptyClipboard();
                hasHostOffer_ = true;
                hostGeneration_ = generation;
                hostFormats_ = formats;
                hostCachedText_ = null;
                hostCachedPng_ = null;
                hostTextFailed_ = false;
                hostPngFailed_ = false;
                hostHtmlFailed_ = false;
                lastReceivedDigest_ = null;

                if ((formats & Wire.FormatHtml) != 0)
                {
                    SetClipboardData(cfHtml_, IntPtr.Zero);
                }
                if ((formats & Wire.FormatText) != 0)
                {
                    SetClipboardData(CfUnicodeText, IntPtr.Zero);
                }
                if ((formats & Wire.FormatImagePng) != 0)
                {
                    if (cfPng_ != 0)
                    {
                        SetClipboardData(cfPng_, IntPtr.Zero);
                    }
                    SetClipboardData(CfDib, IntPtr.Zero);
                }
            }
            finally
            {
                CloseClipboard();
            }
        }

        private void RetryPendingHostOffer()
        {
            if (!hasPendingOffer_)
            {
                return;
            }
            uint gen = pendingOfferGen_;
            byte formats = pendingOfferFormats_;
            hasPendingOffer_ = false;
            if (formats == 0)
            {
                ReleaseOwnedClipboard();
            }
            else
            {
                ApplyHostOffer(gen, formats);
            }
        }

        private void RenderHostFormat(uint format)
        {
            if (!hasHostOffer_)
            {
                return;
            }

            if (format == cfHtml_ && (hostFormats_ & Wire.FormatHtml) != 0 && !hostHtmlFailed_)
            {
                byte[] fragment = FetchFromHost(hostGeneration_, Wire.FormatHtml);
                if (fragment == null)
                {
                    hostHtmlFailed_ = true;
                    return;
                }
                hostHtmlFailed_ = !SetClipboardBytes(cfHtml_, ClipboardHtml.Encode(fragment));
                return;
            }

            if (format == CfUnicodeText && (hostFormats_ & Wire.FormatText) != 0)
            {
                if (hostCachedText_ == null)
                {
                    if (hostTextFailed_)
                    {
                        return;
                    }
                    byte[] utf8 = FetchFromHost(hostGeneration_, Wire.FormatText);
                    if (utf8 == null)
                    {
                        hostTextFailed_ = true;
                        return;
                    }
                    hostCachedText_ = Encoding.UTF8.GetString(utf8);
                }
                byte[] utf16 = Encoding.Unicode.GetBytes(hostCachedText_ + "\0");
                SetClipboardBytes(CfUnicodeText, utf16);
                return;
            }

            if (cfPng_ != 0 && format == cfPng_ && (hostFormats_ & Wire.FormatImagePng) != 0)
            {
                if (hostCachedPng_ == null)
                {
                    if (hostPngFailed_)
                    {
                        return;
                    }
                    hostCachedPng_ = FetchFromHost(hostGeneration_, Wire.FormatImagePng);
                    if (hostCachedPng_ == null)
                    {
                        hostPngFailed_ = true;
                        return;
                    }
                }
                SetClipboardBytes(cfPng_, hostCachedPng_);
                return;
            }

            if (format == CfDib && (hostFormats_ & Wire.FormatImagePng) != 0)
            {
                if (hostCachedPng_ == null)
                {
                    if (hostPngFailed_)
                    {
                        return;
                    }
                    hostCachedPng_ = FetchFromHost(hostGeneration_, Wire.FormatImagePng);
                    if (hostCachedPng_ == null)
                    {
                        hostPngFailed_ = true;
                        return;
                    }
                }
                byte[] dib = PngToDib(hostCachedPng_);
                if (dib != null)
                {
                    SetClipboardBytes(CfDib, dib);
                }
            }
        }

        private byte[] FetchFromHost(uint generation, byte format)
        {
            lock (pendingLock_)
            {
                if (disposed_)
                {
                    return null;
                }
                pendingActive_ = true;
                pendingGen_ = generation;
                pendingFormat_ = format;
                pendingStatus_ = WireDataStatus.Unavailable;
                pendingData_ = null;
                pendingEvent_.Reset();
            }

            if (!send_(WireMessage.ClipboardRequest(generation, format)))
            {
                lock (pendingLock_)
                {
                    pendingActive_ = false;
                }
                return null;
            }

            bool signaled;
            try
            {
                signaled = pendingEvent_.Wait(HostFetchTimeoutMs);
            }
            catch (ObjectDisposedException)
            {
                return null;
            }

            lock (pendingLock_)
            {
                pendingActive_ = false;
                if (!signaled || pendingStatus_ != WireDataStatus.Ok)
                {
                    return null;
                }
                return pendingData_;
            }
        }

        private void CompletePendingFetch(WireMessage message)
        {
            lock (pendingLock_)
            {
                if (disposed_ || !pendingActive_ || message.Generation != pendingGen_
                    || message.Formats != pendingFormat_)
                {
                    return;
                }
                pendingStatus_ = message.Status;
                pendingData_ = message.Data;
                pendingActive_ = false;
                pendingEvent_.Set();
            }
        }

        private void CancelPendingFetch()
        {
            lock (pendingLock_)
            {
                if (disposed_ || !pendingActive_)
                {
                    return;
                }
                pendingStatus_ = WireDataStatus.Unavailable;
                pendingData_ = null;
                pendingActive_ = false;
                pendingEvent_.Set();
            }
        }

        private void ClearHostOwnership()
        {
            hasHostOffer_ = false;
            hostGeneration_ = 0;
            hostFormats_ = 0;
            hostCachedText_ = null;
            hostCachedPng_ = null;
            hostTextFailed_ = false;
            hostPngFailed_ = false;
            hostHtmlFailed_ = false;
        }

        private void HandleHostRequest(uint generation, byte format)
        {
            if ((peerFormats_ & format) == 0)
            {
                return;
            }
            uint sequence = lastGuestSequence_;
            if (generation != guestGeneration_ || (guestFormats_ & format) == 0
                || GetClipboardOwner() == Handle || lastGuestSequence_ != GetClipboardSequenceNumber())
            {
                send_(WireMessage.ClipboardData(generation, format, WireDataStatus.Unavailable, null));
                return;
            }

            try
            {
                if (format == Wire.FormatText)
                {
                    if (!Clipboard.ContainsText(TextDataFormat.UnicodeText))
                    {
                        send_(WireMessage.ClipboardData(
                            generation, format, WireDataStatus.Unavailable, null));
                        return;
                    }
                    string text = Clipboard.GetText(TextDataFormat.UnicodeText);
                    if (String.IsNullOrEmpty(text))
                    {
                        send_(WireMessage.ClipboardData(
                            generation, format, WireDataStatus.Unavailable, null));
                        return;
                    }
                    byte[] utf8 = Encoding.UTF8.GetBytes(text);
                    if (utf8.Length > Wire.MaxTextBytes)
                    {
                        send_(WireMessage.ClipboardData(
                            generation, format, WireDataStatus.Unavailable, null));
                        return;
                    }
                    SendGuestData(generation, sequence, format, utf8);
                    return;
                }

                if (format == Wire.FormatHtml)
                {
                    byte[] fragment = ClipboardHtml.Decode(
                        TryReadRawClipboard(cfHtml_, ClipboardHtml.MaxAllocation));
                    SendGuestData(generation, sequence, format, fragment);
                    return;
                }

                if (format == Wire.FormatImagePng)
                {
                    byte[] rawPng = TryReadRawClipboard(cfPng_, Wire.MaxPngBytes);
                    if (ValidPngHeader(rawPng))
                    {
                        SendGuestData(generation, sequence, format, rawPng);
                        return;
                    }
                    if (sequence != GetClipboardSequenceNumber() || !Clipboard.ContainsImage())
                    {
                        send_(WireMessage.ClipboardData(
                            generation, format, WireDataStatus.Unavailable, null));
                        return;
                    }
                    using (Image image = Clipboard.GetImage())
                    {
                        if (image == null || !ImageWithinLimit(image.Width, image.Height))
                        {
                            send_(WireMessage.ClipboardData(
                                generation, format, WireDataStatus.Unavailable, null));
                            return;
                        }
                        using (var bitmap = new Bitmap(image))
                        using (var stream = new MemoryStream())
                        {
                            bitmap.Save(stream, ImageFormat.Png);
                            byte[] png = stream.ToArray();
                            if (png.Length > Wire.MaxPngBytes)
                            {
                                send_(WireMessage.ClipboardData(
                                    generation, format, WireDataStatus.Unavailable, null));
                                return;
                            }
                            send_(WireMessage.ClipboardData(
                                generation, format, WireDataStatus.Ok, png));
                            return;
                        }
                    }
                }
            }
            catch (ExternalException error)
            {
                Trace.TraceWarning("Could not read guest clipboard for host request: " + error.Message);
            }
            catch (ArgumentException error)
            {
                Trace.TraceWarning("Unsupported guest clipboard content: " + error.Message);
            }
            catch (OutOfMemoryException error)
            {
                Trace.TraceWarning("Could not convert guest clipboard image: " + error.Message);
            }

            send_(WireMessage.ClipboardData(generation, format, WireDataStatus.Unavailable, null));
        }

        private void SendGuestData(uint generation, uint sequence, byte format, byte[] data)
        {
            // WinForms may pump messages or reopen the clipboard during conversion.
            if ((peerFormats_ & format) == 0)
            {
                return;
            }
            if (generation != guestGeneration_ || sequence != GetClipboardSequenceNumber())
            {
                data = null;
            }
            send_(WireMessage.ClipboardData(generation, format,
                data == null ? WireDataStatus.Unavailable : WireDataStatus.Ok, data));
        }

        private byte[] TryReadRawClipboard(uint format, int maxBytes)
        {
            if (format == 0 || !IsClipboardFormatAvailable(format) || !OpenClipboard(Handle))
            {
                return null;
            }
            try
            {
                if (lastGuestSequence_ != GetClipboardSequenceNumber())
                {
                    return null;
                }
                IntPtr handle = GetClipboardData(format);
                if (handle == IntPtr.Zero)
                {
                    return null;
                }
                ulong size = GlobalSize(handle).ToUInt64();
                if (size == 0 || size > (ulong)maxBytes)
                {
                    return null;
                }
                IntPtr ptr = GlobalLock(handle);
                if (ptr == IntPtr.Zero)
                {
                    return null;
                }
                byte[] bytes;
                try
                {
                    bytes = new byte[(int)size];
                    Marshal.Copy(ptr, bytes, 0, bytes.Length);
                }
                finally
                {
                    GlobalUnlock(handle);
                }
                return bytes;
            }
            finally
            {
                CloseClipboard();
            }
        }

        internal static bool ValidPngHeader(byte[] bytes)
        {
            // Verify signature + IHDR chunk header and pixel dimensions without full decode.
            if (bytes == null || bytes.Length < 24 || !Wire.HasPngSignature(bytes, 0, bytes.Length))
            {
                return false;
            }
            if (bytes[12] != (byte)'I' || bytes[13] != (byte)'H'
                || bytes[14] != (byte)'D' || bytes[15] != (byte)'R')
            {
                return false;
            }
            int width = (bytes[16] << 24) | (bytes[17] << 16) | (bytes[18] << 8) | bytes[19];
            int height = (bytes[20] << 24) | (bytes[21] << 16) | (bytes[22] << 8) | bytes[23];
            return ImageWithinLimit(width, height);
        }

        internal static byte[] PngToDib(byte[] png)
        {
            if (!ValidPngHeader(png))
            {
                return null;
            }
            try
            {
                using (var stream = new MemoryStream(png, false))
                using (var decoded = Image.FromStream(stream, false, true))
                {
                    if (!ImageWithinLimit(decoded.Width, decoded.Height))
                    {
                        return null;
                    }
                    int width = decoded.Width;
                    int height = decoded.Height;
                    int rowBytes = width * 4;
                    int imageBytes = rowBytes * height;
                    const int headerBytes = 40;
                    byte[] dib = new byte[headerBytes + imageBytes];

                    WriteInt32(dib, 0, headerBytes);
                    WriteInt32(dib, 4, width);
                    WriteInt32(dib, 8, height);
                    dib[12] = 1;
                    dib[14] = 32;
                    WriteInt32(dib, 20, imageBytes);

                    using (var bitmap = new Bitmap(width, height, PixelFormat.Format32bppArgb))
                    {
                        using (Graphics graphics = Graphics.FromImage(bitmap))
                        {
                            graphics.CompositingMode = CompositingMode.SourceCopy;
                            graphics.DrawImage(decoded, new Rectangle(0, 0, width, height),
                                               0, 0, width, height, GraphicsUnit.Pixel);
                        }
                        Rectangle bounds = new Rectangle(0, 0, width, height);
                        BitmapData data = bitmap.LockBits(bounds, ImageLockMode.ReadOnly,
                                                          PixelFormat.Format32bppArgb);
                        try
                        {
                            for (int y = 0; y < height; ++y)
                            {
                                int srcOffset = y * data.Stride;
                                int dstOffset = headerBytes + (height - 1 - y) * rowBytes;
                                Marshal.Copy(IntPtr.Add(data.Scan0, srcOffset), dib, dstOffset,
                                             rowBytes);
                            }
                        }
                        finally
                        {
                            bitmap.UnlockBits(data);
                        }
                    }
                    return dib;
                }
            }
            catch (ArgumentException error)
            {
                Trace.TraceWarning("Host clipboard PNG could not be converted to DIB: "
                                   + error.Message);
                return null;
            }
            catch (ExternalException error)
            {
                Trace.TraceWarning("Host clipboard PNG failed GDI+ decoding: " + error.Message);
                return null;
            }
            catch (OutOfMemoryException error)
            {
                Trace.TraceWarning("Could not decode host clipboard PNG: " + error.Message);
                return null;
            }
        }

        private static void WriteInt32(byte[] buffer, int offset, int value)
        {
            buffer[offset] = (byte)(value & 0xff);
            buffer[offset + 1] = (byte)((value >> 8) & 0xff);
            buffer[offset + 2] = (byte)((value >> 16) & 0xff);
            buffer[offset + 3] = (byte)((value >> 24) & 0xff);
        }

        private static bool SetClipboardBytes(uint format, byte[] data)
        {
            IntPtr hMem = GlobalAlloc(GmemMoveable, (UIntPtr)data.Length);
            if (hMem == IntPtr.Zero)
            {
                return false;
            }
            IntPtr ptr = GlobalLock(hMem);
            if (ptr == IntPtr.Zero)
            {
                GlobalFree(hMem);
                return false;
            }
            try
            {
                Marshal.Copy(data, 0, ptr, data.Length);
            }
            finally
            {
                GlobalUnlock(hMem);
            }
            if (SetClipboardData(format, hMem) == IntPtr.Zero)
            {
                GlobalFree(hMem);
                return false;
            }
            return true;
        }

        private void ApplyLegacyFromHost(WireMessage message)
        {
            if (message.Type == WireMessageType.ClipboardTextUtf8)
            {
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
                    lastGuestSequence_ = GetClipboardSequenceNumber();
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
                if (!ValidPngHeader(message.ImagePng))
                {
                    Trace.TraceWarning("Host clipboard image dimensions exceed the supported limit");
                    return;
                }
                try
                {
                    using (var stream = new MemoryStream(message.ImagePng, false))
                    using (var decoded = Image.FromStream(stream))
                    using (var bitmap = new Bitmap(decoded))
                    {
                        lastReceivedDigest_ = DigestImage(bitmap);
                        Clipboard.SetImage(bitmap);
                        lastGuestSequence_ = GetClipboardSequenceNumber();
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

        private void SendCurrentClipboardLegacy()
        {
            try
            {
                if (Clipboard.ContainsImage())
                {
                    using (Image image = Clipboard.GetImage())
                    {
                        if (image == null || !ImageWithinLimit(image.Width, image.Height))
                        {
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
                legacyRetryTimer_.Start();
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
                graphics.CompositingMode = CompositingMode.SourceCopy;
                graphics.DrawImage(source, new Rectangle(0, 0, source.Width, source.Height),
                                   0, 0, source.Width, source.Height, GraphicsUnit.Pixel);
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
                            int rowOffset = y * data.Stride;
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
                lock (pendingLock_)
                {
                    if (!disposed_)
                    {
                        disposed_ = true;
                        pendingActive_ = false;
                        pendingEvent_.Set();
                        pendingEvent_.Dispose();
                    }
                }
                legacyRetryTimer_.Stop();
                legacyRetryTimer_.Dispose();
                offerRetryTimer_.Stop();
                offerRetryTimer_.Dispose();
                guestOfferTimer_.Stop();
                guestOfferTimer_.Dispose();
                if (IsHandleCreated)
                {
                    RemoveClipboardFormatListener(Handle);
                }
            }
            base.Dispose(disposing);
        }
    }
}
