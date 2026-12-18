using System;
using Win10Bridge;

internal static class TestWire
{
    private static void Check(bool condition, string name)
    {
        if (!condition)
        {
            throw new Exception(name);
        }
    }

    private static void Main()
    {
        const string text = "OneNote \u03c0 \U0001f600";
        byte[] frame = Wire.Encode(WireMessage.ClipboardText(text));
        Check(frame[0] == 'V' && frame[1] == 'Q' && frame[2] == 'T'
              && frame[3] == '1' && frame[4] == 1 && frame[5] == 2
              && frame[6] == 0 && frame[7] == 0, "VQT1 text header");
        WireMessage message;
        int consumed;
        Check(Wire.TryDecode(frame, 0, frame.Length, out message, out consumed)
              == DecodeStatus.Success && consumed == frame.Length
              && message.Type == WireMessageType.ClipboardTextUtf8
              && message.Text == text, "UTF-8 text round trip");
        Check(Wire.TryDecode(frame, 0, 11, out message, out consumed)
              == DecodeStatus.NeedMoreData && consumed == 0, "Incomplete header");
        Check(Wire.TryDecode(frame, 0, frame.Length - 1, out message, out consumed)
              == DecodeStatus.NeedMoreData && consumed == 0, "Incomplete payload");
        frame[12] = 0xff;
        Check(Wire.TryDecode(frame, 0, frame.Length, out message, out consumed)
              == DecodeStatus.Invalid && consumed == 0, "Invalid UTF-8");

        byte[] png = { 0x89, (byte)'P', (byte)'N', (byte)'G', 0x0d, 0x0a, 0x1a, 0x0a };
        frame = Wire.Encode(WireMessage.ClipboardImage(png));
        Check(frame[5] == 3, "VQT1 image type");
        Check(Wire.TryDecode(frame, 0, frame.Length, out message, out consumed)
              == DecodeStatus.Success && consumed == frame.Length
              && message.Type == WireMessageType.ClipboardImagePng
              && message.ImagePng.Length == png.Length, "PNG round trip");
        for (int i = 0; i < png.Length; ++i)
        {
            Check(message.ImagePng[i] == png[i], "PNG byte");
        }
        frame[12] = 0;
        Check(Wire.TryDecode(frame, 0, frame.Length, out message, out consumed)
              == DecodeStatus.Invalid && consumed == 0, "Invalid PNG signature");
        frame[5] = 1;
        Check(Wire.TryDecode(frame, 0, frame.Length, out message, out consumed)
              == DecodeStatus.Invalid && consumed == 0, "Retired gesture message ID");
        Console.WriteLine("Clipboard wire tests passed.");
    }
}
