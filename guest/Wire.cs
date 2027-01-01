using System;
using System.Text;

namespace Win10Bridge
{
    public enum WireMessageType : byte
    {
        ClipboardTextUtf8 = 2,
        ClipboardImagePng = 3,
        ClipboardCaps = 4,
        ClipboardOffer = 5,
        ClipboardRequest = 6,
        ClipboardData = 7
    }

    public enum WireDataStatus : byte
    {
        Ok = 0,
        Unavailable = 1
    }

    public enum DecodeStatus
    {
        Success,
        NeedMoreData,
        Invalid
    }

    public sealed class WireMessage
    {
        private WireMessage()
        {
        }

        public WireMessageType Type { get; private set; }
        public string Text { get; private set; }
        public byte[] ImagePng { get; private set; }
        public uint Features { get; private set; }
        public bool Ack { get; private set; }
        public uint Generation { get; private set; }
        public byte Formats { get; private set; }
        public WireDataStatus Status { get; private set; }
        public byte[] Data { get; private set; }

        public static WireMessage ClipboardText(string text)
        {
            return new WireMessage
            {
                Type = WireMessageType.ClipboardTextUtf8,
                Text = text
            };
        }

        public static WireMessage ClipboardImage(byte[] png)
        {
            return ClipboardImageOwned(png == null ? null : (byte[])png.Clone());
        }

        internal static WireMessage ClipboardImageOwned(byte[] png)
        {
            return new WireMessage
            {
                Type = WireMessageType.ClipboardImagePng,
                ImagePng = png
            };
        }

        public static WireMessage ClipboardCaps(uint features, bool ack)
        {
            return new WireMessage
            {
                Type = WireMessageType.ClipboardCaps,
                Features = features,
                Ack = ack
            };
        }

        public static WireMessage ClipboardOffer(uint generation, byte formats)
        {
            return new WireMessage
            {
                Type = WireMessageType.ClipboardOffer,
                Generation = generation,
                Formats = formats
            };
        }

        public static WireMessage ClipboardRequest(uint generation, byte format)
        {
            return new WireMessage
            {
                Type = WireMessageType.ClipboardRequest,
                Generation = generation,
                Formats = format
            };
        }

        public static WireMessage ClipboardData(uint generation, byte format, WireDataStatus status,
                                                byte[] data)
        {
            return ClipboardDataOwned(generation, format, status,
                                      data == null ? new byte[0] : (byte[])data.Clone());
        }

        internal static WireMessage ClipboardDataOwned(uint generation, byte format,
                                                       WireDataStatus status, byte[] data)
        {
            return new WireMessage
            {
                Type = WireMessageType.ClipboardData,
                Generation = generation,
                Formats = format,
                Status = status,
                Data = data ?? new byte[0]
            };
        }
    }

    public static class Wire
    {
        public const int HeaderSize = 12;
        public const int ControlSize = 5;
        public const int DataHeaderSize = 6;
        public const int MaxTextBytes = 4 * 1024 * 1024;
        public const int MaxPngBytes = 16 * 1024 * 1024;
        public const int MaxHtmlBytes = 16 * 1024 * 1024;
        public const int MaxImagePixels = 16 * 1024 * 1024;
        public const int MaxFrameSize = HeaderSize + DataHeaderSize + MaxPngBytes;

        public const uint FeatureLazy = 1u << 0;
        public const uint FeatureHtml = 1u << 1;
        public const byte FormatText = 1 << 0;
        public const byte FormatImagePng = 1 << 1;
        public const byte FormatHtml = 1 << 2;
        public const byte LegacyFormats = FormatText | FormatImagePng;
        public const byte FormatMask = LegacyFormats | FormatHtml;

        private static readonly byte[] Magic = new byte[]
        {
            (byte)'V', (byte)'Q', (byte)'T', (byte)'1'
        };
        private static readonly UTF8Encoding StrictUtf8 = new UTF8Encoding(false, true);
        private static readonly byte[] PngSignature = new byte[]
        {
            0x89, (byte)'P', (byte)'N', (byte)'G', 0x0d, 0x0a, 0x1a, 0x0a
        };

        public static bool IsSingleFormat(byte format)
        {
            return format == FormatText || format == FormatImagePng || format == FormatHtml;
        }

        public static bool HasPngSignature(byte[] bytes, int offset, int count)
        {
            if (bytes == null || count < PngSignature.Length)
            {
                return false;
            }
            for (int index = 0; index < PngSignature.Length; ++index)
            {
                if (bytes[offset + index] != PngSignature[index])
                {
                    return false;
                }
            }
            return true;
        }

        public static byte[] Encode(WireMessage message)
        {
            if (message == null)
            {
                throw new ArgumentNullException("message");
            }

            byte type;
            byte[] payload;
            if (message.Type == WireMessageType.ClipboardTextUtf8)
            {
                if (message.Text == null)
                {
                    throw new ArgumentException("Clipboard text cannot be null", "message");
                }
                payload = StrictUtf8.GetBytes(message.Text);
                if (payload.Length > MaxTextBytes)
                {
                    throw new ArgumentException("Clipboard text exceeds the size limit", "message");
                }
                type = (byte)WireMessageType.ClipboardTextUtf8;
            }
            else if (message.Type == WireMessageType.ClipboardImagePng)
            {
                payload = message.ImagePng;
                if (payload == null || payload.Length > MaxPngBytes
                    || !HasPngSignature(payload, 0, payload.Length))
                {
                    throw new ArgumentException("Invalid or oversized PNG clipboard data", "message");
                }
                type = (byte)WireMessageType.ClipboardImagePng;
            }
            else if (message.Type == WireMessageType.ClipboardCaps)
            {
                payload = new byte[ControlSize];
                WriteUInt32LittleEndian(payload, 0, message.Features);
                payload[4] = message.Ack ? (byte)1 : (byte)0;
                type = (byte)WireMessageType.ClipboardCaps;
            }
            else if (message.Type == WireMessageType.ClipboardOffer)
            {
                if ((message.Formats & ~FormatMask) != 0)
                {
                    throw new ArgumentException("Unknown clipboard format bits", "message");
                }
                payload = new byte[ControlSize];
                WriteUInt32LittleEndian(payload, 0, message.Generation);
                payload[4] = message.Formats;
                type = (byte)WireMessageType.ClipboardOffer;
            }
            else if (message.Type == WireMessageType.ClipboardRequest)
            {
                if (!IsSingleFormat(message.Formats))
                {
                    throw new ArgumentException("Clipboard request requires one format", "message");
                }
                payload = new byte[ControlSize];
                WriteUInt32LittleEndian(payload, 0, message.Generation);
                payload[4] = message.Formats;
                type = (byte)WireMessageType.ClipboardRequest;
            }
            else if (message.Type == WireMessageType.ClipboardData)
            {
                byte[] content = message.Data ?? new byte[0];
                if (!ValidDataContent(message.Formats, message.Status, content, 0, content.Length))
                {
                    throw new ArgumentException("Invalid clipboard data payload", "message");
                }
                payload = new byte[DataHeaderSize + content.Length];
                WriteUInt32LittleEndian(payload, 0, message.Generation);
                payload[4] = message.Formats;
                payload[5] = (byte)message.Status;
                if (content.Length != 0)
                {
                    Buffer.BlockCopy(content, 0, payload, DataHeaderSize, content.Length);
                }
                type = (byte)WireMessageType.ClipboardData;
            }
            else
            {
                throw new ArgumentException("Unknown message type", "message");
            }

            byte[] frame = new byte[HeaderSize + payload.Length];
            Buffer.BlockCopy(Magic, 0, frame, 0, Magic.Length);
            frame[4] = 1;
            frame[5] = type;
            WriteUInt16LittleEndian(frame, 6, 0);
            WriteUInt32LittleEndian(frame, 8, (uint)payload.Length);
            if (payload.Length != 0)
            {
                Buffer.BlockCopy(payload, 0, frame, HeaderSize, payload.Length);
            }
            return frame;
        }

        public static DecodeStatus TryDecode(byte[] buffer, int offset, int count,
                                             out WireMessage message, out int bytesConsumed)
        {
            message = null;
            bytesConsumed = 0;
            if (buffer == null)
            {
                throw new ArgumentNullException("buffer");
            }
            if (offset < 0 || count < 0 || offset > buffer.Length - count)
            {
                throw new ArgumentOutOfRangeException("count");
            }
            if (count < HeaderSize)
            {
                return DecodeStatus.NeedMoreData;
            }
            if (buffer[offset] != Magic[0] || buffer[offset + 1] != Magic[1]
                || buffer[offset + 2] != Magic[2] || buffer[offset + 3] != Magic[3]
                || buffer[offset + 4] != 1 || ReadUInt16LittleEndian(buffer, offset + 6) != 0)
            {
                return DecodeStatus.Invalid;
            }

            byte type = buffer[offset + 5];
            uint payloadLength = ReadUInt32LittleEndian(buffer, offset + 8);
            uint minimum = 0;
            uint maximum;
            if (type == (byte)WireMessageType.ClipboardTextUtf8)
            {
                maximum = MaxTextBytes;
            }
            else if (type == (byte)WireMessageType.ClipboardImagePng)
            {
                maximum = MaxPngBytes;
            }
            else if (type == (byte)WireMessageType.ClipboardCaps
                     || type == (byte)WireMessageType.ClipboardOffer
                     || type == (byte)WireMessageType.ClipboardRequest)
            {
                minimum = ControlSize;
                maximum = ControlSize;
            }
            else if (type == (byte)WireMessageType.ClipboardData)
            {
                minimum = DataHeaderSize;
                maximum = DataHeaderSize + MaxPngBytes;
            }
            else
            {
                return DecodeStatus.Invalid;
            }

            if (payloadLength < minimum || payloadLength > maximum)
            {
                return DecodeStatus.Invalid;
            }
            int frameLength = HeaderSize + (int)payloadLength;
            if (count < frameLength)
            {
                return DecodeStatus.NeedMoreData;
            }

            int payloadOffset = offset + HeaderSize;
            if (type == (byte)WireMessageType.ClipboardTextUtf8)
            {
                try
                {
                    message = WireMessage.ClipboardText(
                        StrictUtf8.GetString(buffer, payloadOffset, (int)payloadLength));
                }
                catch (DecoderFallbackException)
                {
                    return DecodeStatus.Invalid;
                }
            }
            else if (type == (byte)WireMessageType.ClipboardImagePng)
            {
                if (!HasPngSignature(buffer, payloadOffset, (int)payloadLength))
                {
                    return DecodeStatus.Invalid;
                }
                byte[] png = new byte[(int)payloadLength];
                Buffer.BlockCopy(buffer, payloadOffset, png, 0, png.Length);
                message = WireMessage.ClipboardImageOwned(png);
            }
            else if (type == (byte)WireMessageType.ClipboardCaps)
            {
                byte ack = buffer[payloadOffset + 4];
                if (ack > 1)
                {
                    return DecodeStatus.Invalid;
                }
                message = WireMessage.ClipboardCaps(
                    ReadUInt32LittleEndian(buffer, payloadOffset), ack != 0);
            }
            else if (type == (byte)WireMessageType.ClipboardOffer)
            {
                byte formats = buffer[payloadOffset + 4];
                if ((formats & ~FormatMask) != 0)
                {
                    return DecodeStatus.Invalid;
                }
                message = WireMessage.ClipboardOffer(
                    ReadUInt32LittleEndian(buffer, payloadOffset), formats);
            }
            else if (type == (byte)WireMessageType.ClipboardRequest)
            {
                byte format = buffer[payloadOffset + 4];
                if (!IsSingleFormat(format))
                {
                    return DecodeStatus.Invalid;
                }
                message = WireMessage.ClipboardRequest(
                    ReadUInt32LittleEndian(buffer, payloadOffset), format);
            }
            else
            {
                uint generation = ReadUInt32LittleEndian(buffer, payloadOffset);
                byte format = buffer[payloadOffset + 4];
                byte rawStatus = buffer[payloadOffset + 5];
                if (rawStatus > (byte)WireDataStatus.Unavailable)
                {
                    return DecodeStatus.Invalid;
                }
                WireDataStatus status = (WireDataStatus)rawStatus;
                int contentOffset = payloadOffset + DataHeaderSize;
                int contentLength = (int)payloadLength - DataHeaderSize;
                if (!ValidDataContent(format, status, buffer, contentOffset, contentLength))
                {
                    return DecodeStatus.Invalid;
                }
                byte[] data = new byte[contentLength];
                if (contentLength != 0)
                {
                    Buffer.BlockCopy(buffer, contentOffset, data, 0, contentLength);
                }
                message = WireMessage.ClipboardDataOwned(generation, format, status, data);
            }

            bytesConsumed = frameLength;
            return DecodeStatus.Success;
        }

        internal static bool ValidDataContent(byte format, WireDataStatus status, byte[] bytes,
                                             int offset, int count)
        {
            if (!IsSingleFormat(format))
            {
                return false;
            }
            if (status == WireDataStatus.Unavailable)
            {
                return count == 0;
            }
            if (status != WireDataStatus.Ok)
            {
                return false;
            }
            if (format == FormatText || format == FormatHtml)
            {
                if (count > (format == FormatHtml ? MaxHtmlBytes : MaxTextBytes))
                {
                    return false;
                }
                if (format == FormatHtml
                    && (count == 0 || Array.IndexOf(bytes, (byte)0, offset, count) >= 0))
                {
                    return false;
                }
                try
                {
                    StrictUtf8.GetCharCount(bytes, offset, count);
                    return true;
                }
                catch (DecoderFallbackException)
                {
                    return false;
                }
            }
            return count <= MaxPngBytes && HasPngSignature(bytes, offset, count);
        }

        private static void WriteUInt16LittleEndian(byte[] bytes, int offset, ushort value)
        {
            bytes[offset] = (byte)(value & 0xff);
            bytes[offset + 1] = (byte)(value >> 8);
        }

        private static void WriteUInt32LittleEndian(byte[] bytes, int offset, uint value)
        {
            for (int index = 0; index < 4; ++index)
            {
                bytes[offset + index] = (byte)(value >> (8 * index));
            }
        }

        private static ushort ReadUInt16LittleEndian(byte[] bytes, int offset)
        {
            return (ushort)(bytes[offset] | (bytes[offset + 1] << 8));
        }

        private static uint ReadUInt32LittleEndian(byte[] bytes, int offset)
        {
            return (uint)bytes[offset] | ((uint)bytes[offset + 1] << 8)
                | ((uint)bytes[offset + 2] << 16) | ((uint)bytes[offset + 3] << 24);
        }
    }
}
