using System;
using System.Text;

namespace Win10Bridge
{
    public enum WireMessageType : byte
    {
        TouchGesture = 1,
        ClipboardTextUtf8 = 2,
        ClipboardImagePng = 3
    }

    public enum GesturePhase : byte
    {
        Begin = 0,
        Update = 1,
        End = 2,
        Cancel = 3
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
        public GesturePhase Phase { get; private set; }
        public float DeltaX { get; private set; }
        public float DeltaY { get; private set; }
        public float Scale { get; private set; }
        public string Text { get; private set; }
        public byte[] ImagePng { get; private set; }

        public static WireMessage Touch(GesturePhase phase, float dx, float dy, float scale)
        {
            // Begin carries normalized anchor coordinates; other phases carry pixel deltas.
            return new WireMessage
            {
                Type = WireMessageType.TouchGesture,
                Phase = phase,
                DeltaX = dx,
                DeltaY = dy,
                Scale = scale
            };
        }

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
            return new WireMessage
            {
                Type = WireMessageType.ClipboardImagePng,
                ImagePng = png == null ? null : (byte[])png.Clone()
            };
        }
    }

    public static class Wire
    {
        public const int HeaderSize = 12;
        public const int TouchPayloadSize = 16;
        public const int MaxTextBytes = 4 * 1024 * 1024;
        public const int MaxPngBytes = 16 * 1024 * 1024;
        public const int MaxImagePixels = 16 * 1024 * 1024;

        private static readonly byte[] Magic = new byte[]
        {
            (byte)'V', (byte)'Q', (byte)'T', (byte)'1'
        };
        private static readonly UTF8Encoding StrictUtf8 = new UTF8Encoding(false, true);
        private static readonly byte[] PngSignature = new byte[]
        {
            0x89, (byte)'P', (byte)'N', (byte)'G', 0x0d, 0x0a, 0x1a, 0x0a
        };

        public static byte[] Encode(WireMessage message)
        {
            if (message == null)
            {
                throw new ArgumentNullException("message");
            }

            byte type;
            byte[] payload;
            if (message.Type == WireMessageType.TouchGesture)
            {
                if ((byte)message.Phase > (byte)GesturePhase.Cancel)
                {
                    throw new ArgumentException("Invalid gesture phase", "message");
                }
                if (Single.IsNaN(message.DeltaX) || Single.IsInfinity(message.DeltaX)
                    || Single.IsNaN(message.DeltaY) || Single.IsInfinity(message.DeltaY)
                    || Single.IsNaN(message.Scale) || Single.IsInfinity(message.Scale))
                {
                    throw new ArgumentException("Gesture values must be finite", "message");
                }
                if (message.Scale <= 0.0f)
                {
                    throw new ArgumentException("Gesture scale must be positive", "message");
                }

                type = (byte)WireMessageType.TouchGesture;
                payload = new byte[TouchPayloadSize];
                payload[0] = (byte)message.Phase;
                WriteSingleLittleEndian(payload, 4, message.DeltaX);
                WriteSingleLittleEndian(payload, 8, message.DeltaY);
                WriteSingleLittleEndian(payload, 12, message.Scale);
            }
            else if (message.Type == WireMessageType.ClipboardTextUtf8)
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
                if (payload == null || payload.Length > MaxPngBytes || !HasPngSignature(payload, 0, payload.Length))
                {
                    throw new ArgumentException("Invalid or oversized PNG clipboard data", "message");
                }
                type = (byte)WireMessageType.ClipboardImagePng;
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
            uint maximum;
            if (type == (byte)WireMessageType.TouchGesture)
            {
                if (payloadLength != TouchPayloadSize)
                {
                    return DecodeStatus.Invalid;
                }
                maximum = TouchPayloadSize;
            }
            else if (type == (byte)WireMessageType.ClipboardTextUtf8)
            {
                maximum = MaxTextBytes;
            }
            else if (type == (byte)WireMessageType.ClipboardImagePng)
            {
                maximum = MaxPngBytes;
            }
            else
            {
                return DecodeStatus.Invalid;
            }

            if (payloadLength > maximum)
            {
                return DecodeStatus.Invalid;
            }
            int frameLength = HeaderSize + (int)payloadLength;
            if (count < frameLength)
            {
                return DecodeStatus.NeedMoreData;
            }

            int payloadOffset = offset + HeaderSize;
            if (type == (byte)WireMessageType.TouchGesture)
            {
                byte phase = buffer[payloadOffset];
                if (phase > (byte)GesturePhase.Cancel || buffer[payloadOffset + 1] != 0
                    || buffer[payloadOffset + 2] != 0 || buffer[payloadOffset + 3] != 0)
                {
                    return DecodeStatus.Invalid;
                }
                float dx = ReadSingleLittleEndian(buffer, payloadOffset + 4);
                float dy = ReadSingleLittleEndian(buffer, payloadOffset + 8);
                float scale = ReadSingleLittleEndian(buffer, payloadOffset + 12);
                if (Single.IsNaN(dx) || Single.IsInfinity(dx) || Single.IsNaN(dy)
                    || Single.IsInfinity(dy) || Single.IsNaN(scale) || Single.IsInfinity(scale)
                    || scale <= 0.0f)
                {
                    return DecodeStatus.Invalid;
                }
                message = WireMessage.Touch((GesturePhase)phase, dx, dy, scale);
            }
            else if (type == (byte)WireMessageType.ClipboardTextUtf8)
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
            else
            {
                if (!HasPngSignature(buffer, payloadOffset, (int)payloadLength))
                {
                    return DecodeStatus.Invalid;
                }
                byte[] png = new byte[(int)payloadLength];
                Buffer.BlockCopy(buffer, payloadOffset, png, 0, png.Length);
                message = WireMessage.ClipboardImage(png);
            }

            bytesConsumed = frameLength;
            return DecodeStatus.Success;
        }

        private static bool HasPngSignature(byte[] bytes, int offset, int count)
        {
            if (count < PngSignature.Length)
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

        private static void WriteSingleLittleEndian(byte[] bytes, int offset, float value)
        {
            byte[] raw = BitConverter.GetBytes(value);
            if (!BitConverter.IsLittleEndian)
            {
                Array.Reverse(raw);
            }
            Buffer.BlockCopy(raw, 0, bytes, offset, 4);
        }

        private static float ReadSingleLittleEndian(byte[] bytes, int offset)
        {
            byte[] raw = new byte[4];
            Buffer.BlockCopy(bytes, offset, raw, 0, 4);
            if (!BitConverter.IsLittleEndian)
            {
                Array.Reverse(raw);
            }
            return BitConverter.ToSingle(raw, 0);
        }
    }
}
