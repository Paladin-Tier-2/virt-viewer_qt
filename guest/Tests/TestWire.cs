using System;
using System.Text;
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

    private static void TestHtml()
    {
        const string body = "<b>\u03c0 \U0001f600</b>";
        byte[] fragment = Encoding.UTF8.GetBytes(body);
        byte[] html = ClipboardHtml.Encode(fragment);
        string header = Encoding.ASCII.GetString(html);
        int first = header.IndexOf("<b>", StringComparison.Ordinal);
        int last = header.IndexOf("<!--EndFragment-->", StringComparison.Ordinal);
        Check(header.Contains("StartFragment:" + first.ToString("D10"))
              && header.Contains("EndFragment:" + last.ToString("D10"))
              && header.Contains("EndHTML:" + (html.Length - 1).ToString("D10"))
              && html[html.Length - 1] == 0 && last - first == fragment.Length, "CF_HTML byte offsets");
        Check(Encoding.UTF8.GetString(ClipboardHtml.Decode(html)) == body, "CF_HTML round trip");
        byte[] bad = (byte[])html.Clone();
        bad[first] = 0xff;
        Check(ClipboardHtml.Decode(bad) == null, "Invalid HTML UTF-8");
        bad[first] = 0;
        Check(ClipboardHtml.Decode(bad) == null, "Embedded HTML NUL");
        foreach (string field in new[] { "StartHTML:", "EndHTML:", "StartFragment:", "EndFragment:" })
        {
            bad = (byte[])html.Clone();
            int offset = header.IndexOf(field, StringComparison.Ordinal) + field.Length;
            Encoding.ASCII.GetBytes("9999999999", 0, 10, bad, offset);
            Check(ClipboardHtml.Decode(bad) == null, "Invalid offset " + field);
        }
        Array.Resize(ref html, last - 1);
        Check(ClipboardHtml.Decode(html) == null, "Truncated CF_HTML");
        WireMessage message;
        int consumed;
        byte[] frame = Wire.Encode(WireMessage.ClipboardData(42, Wire.FormatHtml, WireDataStatus.Ok, fragment));
        Check(Wire.TryDecode(frame, 0, frame.Length, out message, out consumed) == DecodeStatus.Success
              && message.Formats == Wire.FormatHtml && Encoding.UTF8.GetString(message.Data) == body,
              "HTML data round trip");
        frame[Wire.HeaderSize + Wire.DataHeaderSize] = 0;
        Check(Wire.TryDecode(frame, 0, frame.Length, out message, out consumed) == DecodeStatus.Invalid,
              "Embedded HTML NUL on wire");
    }

    private static void Main()
    {
        TestHtml();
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

        frame = Wire.Encode(WireMessage.ClipboardCaps(Wire.FeatureLazy, true));
        Check(frame[5] == 4 && frame.Length == Wire.HeaderSize + Wire.ControlSize, "Caps header");
        Check(Wire.TryDecode(frame, 0, frame.Length, out message, out consumed)
              == DecodeStatus.Success && consumed == frame.Length
              && message.Type == WireMessageType.ClipboardCaps
              && message.Features == Wire.FeatureLazy && message.Ack, "Caps round trip");
        frame[16] = 2;
        Check(Wire.TryDecode(frame, 0, frame.Length, out message, out consumed)
              == DecodeStatus.Invalid, "Caps invalid ack");

        frame = Wire.Encode(WireMessage.ClipboardOffer(7, Wire.FormatMask));
        Check(frame[5] == 5, "Offer header");
        Check(Wire.TryDecode(frame, 0, frame.Length, out message, out consumed)
              == DecodeStatus.Success && message.Type == WireMessageType.ClipboardOffer
              && message.Generation == 7 && message.Formats == Wire.FormatMask, "Offer round trip");
        frame[16] = 0x80;
        Check(Wire.TryDecode(frame, 0, frame.Length, out message, out consumed)
              == DecodeStatus.Invalid, "Offer unknown format bit");

        frame = Wire.Encode(WireMessage.ClipboardRequest(7, Wire.FormatImagePng));
        Check(frame[5] == 6, "Request header");
        Check(Wire.TryDecode(frame, 0, frame.Length, out message, out consumed)
              == DecodeStatus.Success && message.Type == WireMessageType.ClipboardRequest
              && message.Generation == 7 && message.Formats == Wire.FormatImagePng,
              "Request round trip");
        frame[16] = Wire.FormatMask;
        Check(Wire.TryDecode(frame, 0, frame.Length, out message, out consumed)
              == DecodeStatus.Invalid, "Request multiple formats");

        byte[] utf8 = Encoding.UTF8.GetBytes(text);
        frame = Wire.Encode(WireMessage.ClipboardData(7, Wire.FormatText, WireDataStatus.Ok, utf8));
        Check(frame[5] == 7, "Data header");
        Check(Wire.TryDecode(frame, 0, frame.Length, out message, out consumed)
              == DecodeStatus.Success && message.Type == WireMessageType.ClipboardData
              && message.Generation == 7 && message.Formats == Wire.FormatText
              && message.Status == WireDataStatus.Ok
              && Encoding.UTF8.GetString(message.Data) == text, "Data text round trip");

        frame = Wire.Encode(WireMessage.ClipboardData(
            7, Wire.FormatImagePng, WireDataStatus.Unavailable, new byte[0]));
        Check(frame[5] == 7 && Wire.TryDecode(frame, 0, frame.Length, out message, out consumed)
              == DecodeStatus.Success && message.Status == WireDataStatus.Unavailable
              && message.Data.Length == 0, "Data unavailable round trip");

        // Negative decode boundary checks for control and data frames.
        byte[] shortCaps = new byte[Wire.HeaderSize + 4];
        Buffer.BlockCopy(Wire.Encode(WireMessage.ClipboardCaps(Wire.FeatureLazy, false)), 0,
                         shortCaps, 0, shortCaps.Length);
        shortCaps[8] = 4;
        Check(Wire.TryDecode(shortCaps, 0, shortCaps.Length, out message, out consumed)
              == DecodeStatus.Invalid, "Short control frame");

        byte[] badStatus = Wire.Encode(WireMessage.ClipboardData(
            7, Wire.FormatText, WireDataStatus.Unavailable, new byte[0]));
        badStatus[17] = 2;
        Check(Wire.TryDecode(badStatus, 0, badStatus.Length, out message, out consumed)
              == DecodeStatus.Invalid, "Unknown data status");

        byte[] nonEmptyUnavail = Wire.Encode(WireMessage.ClipboardData(
            7, Wire.FormatText, WireDataStatus.Ok, utf8));
        nonEmptyUnavail[17] = (byte)WireDataStatus.Unavailable;
        Check(Wire.TryDecode(nonEmptyUnavail, 0, nonEmptyUnavail.Length, out message, out consumed)
              == DecodeStatus.Invalid, "Non-empty unavailable data");

        byte[] badUtf8Data = Wire.Encode(WireMessage.ClipboardData(
            7, Wire.FormatText, WireDataStatus.Ok, utf8));
        badUtf8Data[18] = 0xff;
        Check(Wire.TryDecode(badUtf8Data, 0, badUtf8Data.Length, out message, out consumed)
              == DecodeStatus.Invalid, "Invalid UTF-8 in ClipboardData");

        byte[] badPngData = Wire.Encode(WireMessage.ClipboardData(
            7, Wire.FormatImagePng, WireDataStatus.Ok, png));
        badPngData[18] = 0;
        Check(Wire.TryDecode(badPngData, 0, badPngData.Length, out message, out consumed)
              == DecodeStatus.Invalid, "Invalid PNG in ClipboardData");

        Console.WriteLine("Clipboard wire tests passed.");
    }
}
