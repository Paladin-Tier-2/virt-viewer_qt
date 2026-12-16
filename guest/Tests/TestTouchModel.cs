using System;
using Win10Bridge;

internal static class TestTouchModel
{
    private static int assertions_;

    private static int Main()
    {
        BeginPlacesSymmetricContacts();
        UpdateMovesAndScalesContacts();
        ScaleIsClampedAtBothLimits();
        ContactsStayInsideSupportedScreenEdges();
        FinishReturnsContactsAndResetsTheModel();
        EndReturnsContactsAndResetsTheModel();
        InvalidScreenRectanglesAreRejected();
        InvalidWirePacketsAreRejected();
        WireFramesMatchTheHostContract();
        PartialWireFramesAreRetained();
        ClipboardTextRoundTripsAsUtf8();
        Console.WriteLine("Passed " + assertions_ + " assertions.");
        return 0;
    }

    private static void BeginPlacesSymmetricContacts()
    {
        var model = new TouchModel();
        TouchPair contacts = model.Begin(468.0f, 526.0f, new ScreenRect(0, 0, 937, 1052));

        AssertEqual(393, contacts.First.X, "left contact");
        AssertEqual(543, contacts.Second.X, "right contact");
        AssertEqual(526, contacts.First.Y, "first contact y");
        AssertEqual(526, contacts.Second.Y, "second contact y");
        AssertTrue(model.Active, "model is active after Begin");
    }

    private static void UpdateMovesAndScalesContacts()
    {
        var model = new TouchModel();
        model.Begin(468.0f, 526.0f, new ScreenRect(0, 0, 937, 1052));
        TouchPair contacts = model.Update(30.0f, 20.0f, 1.2f,
                                          new ScreenRect(0, 0, 937, 1052));

        AssertEqual(408, contacts.First.X, "updated left contact");
        AssertEqual(588, contacts.Second.X, "updated right contact");
        AssertEqual(546, contacts.First.Y, "updated first contact y");
        AssertEqual(546, contacts.Second.Y, "updated second contact y");
    }

    private static void ScaleIsClampedAtBothLimits()
    {
        var model = new TouchModel();
        model.Begin(960.0f, 540.0f, new ScreenRect(0, 0, 1920, 1080));
        TouchPair zoomedOut = model.Update(0.0f, 0.0f, 0.001f,
                                           new ScreenRect(0, 0, 1920, 1080));
        AssertEqual(948, zoomedOut.First.X, "minimum radius left contact");
        AssertEqual(972, zoomedOut.Second.X, "minimum radius right contact");

        TouchPair zoomedIn = model.Update(0.0f, 0.0f, 100.0f,
                                          new ScreenRect(0, 0, 1920, 1080));
        AssertEqual(474, zoomedIn.First.X, "maximum radius left contact");
        AssertEqual(1446, zoomedIn.Second.X, "maximum radius right contact");
    }

    private static void ContactsStayInsideSupportedScreenEdges()
    {
        AssertEdgeClamping(937, 1052);
        AssertEdgeClamping(1920, 1080);
        AssertEdgeClamping(2519, 1352);
    }

    private static void AssertEdgeClamping(int width, int height)
    {
        var rect = new ScreenRect(0, 0, width, height);
        var model = new TouchModel();
        TouchPair contacts = model.Begin(0.0f, (float)height,
                                         new ScreenRect(0, 0, width, height));
        AssertInside(contacts.First, rect, "first contact at screen edge");
        AssertInside(contacts.Second, rect, "second contact at screen edge");

        contacts = model.Update(-1000.0f, 1000.0f, 100.0f, rect);
        AssertInside(contacts.First, rect, "first contact after edge update");
        AssertInside(contacts.Second, rect, "second contact after edge update");
    }

    private static void FinishReturnsContactsAndResetsTheModel()
    {
        var model = new TouchModel();
        TouchPair contacts = model.Begin(500.0f, 400.0f,
                                         new ScreenRect(0, 0, 1920, 1080));
        TouchPair finalContacts = model.Cancel();

        AssertEqual(contacts.First.X, finalContacts.First.X, "final first contact");
        AssertEqual(contacts.Second.X, finalContacts.Second.X, "final second contact");
        AssertTrue(!model.Active, "model is idle after Cancel");
        AssertThrows<InvalidOperationException>(
            delegate { model.End(); }, "End rejects an idle gesture");
    }

    private static void EndReturnsContactsAndResetsTheModel()
    {
        var model = new TouchModel();
        TouchPair contacts = model.Begin(500.0f, 400.0f,
                                         new ScreenRect(0, 0, 1920, 1080));
        TouchPair finalContacts = model.End();

        AssertEqual(contacts.First.X, finalContacts.First.X, "ended first contact");
        AssertEqual(contacts.Second.X, finalContacts.Second.X, "ended second contact");
        AssertTrue(!model.Active, "model is idle after End");
    }

    private static void InvalidWirePacketsAreRejected()
    {
        byte[] frame = Wire.Encode(WireMessage.Touch(GesturePhase.Begin, 0.0f, 0.0f, 1.0f));
        frame[12] = 0xff;

        WireMessage message;
        int bytesConsumed;
        DecodeStatus status = Wire.TryDecode(frame, 0, frame.Length,
                                             out message, out bytesConsumed);
        AssertTrue(status == DecodeStatus.Invalid, "invalid gesture phase is rejected");
        AssertEqual(0, bytesConsumed, "invalid frame consumes no bytes");

        frame = Wire.Encode(WireMessage.ClipboardText("valid"));
        frame[12] = 0xff;
        status = Wire.TryDecode(frame, 0, frame.Length,
                                out message, out bytesConsumed);
        AssertTrue(status == DecodeStatus.Invalid, "invalid UTF-8 is rejected");
        AssertEqual(0, bytesConsumed, "invalid UTF-8 consumes no bytes");
    }

    private static void WireFramesMatchTheHostContract()
    {
        byte[] frame = Wire.Encode(
            WireMessage.Touch(GesturePhase.Begin, -2.0f, 3.5f, 1.25f));

        AssertEqual(28, frame.Length, "touch frame length");
        AssertEqual((int)'V', frame[0], "magic byte 0");
        AssertEqual((int)'Q', frame[1], "magic byte 1");
        AssertEqual((int)'T', frame[2], "magic byte 2");
        AssertEqual((int)'1', frame[3], "magic byte 3");
        AssertEqual(1, frame[4], "wire version");
        AssertEqual((int)WireMessageType.TouchGesture, frame[5], "message type");
        AssertEqual(16, frame[8], "touch payload length");
        AssertEqual(0, frame[9], "payload length byte 1");
        AssertEqual(0, frame[10], "payload length byte 2");
        AssertEqual(0, frame[11], "payload length byte 3");
        AssertEqual(0, frame[16], "little-endian x byte 0");
        AssertEqual(0, frame[17], "little-endian x byte 1");
        AssertEqual(0, frame[18], "little-endian x byte 2");
        AssertEqual(192, frame[19], "little-endian x byte 3");
        AssertEqual(0, frame[20], "little-endian y byte 0");
        AssertEqual(0, frame[21], "little-endian y byte 1");
        AssertEqual(96, frame[22], "little-endian y byte 2");
        AssertEqual(64, frame[23], "little-endian y byte 3");
        AssertEqual(0, frame[24], "little-endian scale byte 0");
        AssertEqual(0, frame[25], "little-endian scale byte 1");
        AssertEqual(160, frame[26], "little-endian scale byte 2");
        AssertEqual(63, frame[27], "little-endian scale byte 3");

        WireMessage decoded;
        int bytesConsumed;
        DecodeStatus status = Wire.TryDecode(frame, 0, frame.Length,
                                             out decoded, out bytesConsumed);
        AssertTrue(status == DecodeStatus.Success, "host-compatible touch frame decodes");
        AssertEqual(frame.Length, bytesConsumed, "decoded touch frame size");
        AssertTrue(decoded.DeltaX == -2.0f, "decoded x delta");
        AssertTrue(decoded.DeltaY == 3.5f, "decoded y delta");
        AssertTrue(decoded.Scale == 1.25f, "decoded scale");
    }

    private static void PartialWireFramesAreRetained()
    {
        byte[] frame = Wire.Encode(WireMessage.Touch(GesturePhase.Update, 1.0f, 2.0f, 1.1f));
        WireMessage decoded;
        int bytesConsumed;
        DecodeStatus status = Wire.TryDecode(frame, 0, 11,
                                             out decoded, out bytesConsumed);
        AssertTrue(status == DecodeStatus.NeedMoreData, "short VQT1 header is retained");
        AssertEqual(0, bytesConsumed, "short frame consumes no bytes");

        status = Wire.TryDecode(frame, 0, frame.Length - 1,
                                out decoded, out bytesConsumed);
        AssertTrue(status == DecodeStatus.NeedMoreData, "short VQT1 payload is retained");
        AssertEqual(0, bytesConsumed, "incomplete payload consumes no bytes");
    }

    private static void ClipboardTextRoundTripsAsUtf8()
    {
        const string text = "OneNote \u03c0 \U0001f600";
        byte[] frame = Wire.Encode(WireMessage.ClipboardText(text));
        WireMessage decoded;
        int bytesConsumed;
        DecodeStatus status = Wire.TryDecode(frame, 0, frame.Length,
                                             out decoded, out bytesConsumed);

        AssertTrue(status == DecodeStatus.Success, "clipboard text frame decodes");
        AssertTrue(decoded.Type == WireMessageType.ClipboardTextUtf8,
                   "clipboard text message type");
        AssertTrue(decoded.Text == text, "clipboard Unicode survives UTF-8 framing");
        AssertEqual(frame.Length, bytesConsumed, "clipboard frame size");
    }

    private static void InvalidScreenRectanglesAreRejected()
    {
        var model = new TouchModel();
        AssertThrows<ArgumentOutOfRangeException>(
            delegate { model.Begin(100.0f, 100.0f, new ScreenRect()); },
            "Begin rejects a default screen rectangle");
        AssertTrue(!model.Active, "invalid Begin leaves the model idle");
    }

    private static void AssertInside(TouchPoint point, ScreenRect rect, string name)
    {
        AssertTrue(point.X >= rect.X + 4 && point.X <= rect.X + rect.Width - 5,
                   name + " x");
        AssertTrue(point.Y >= rect.Y + 4 && point.Y <= rect.Y + rect.Height - 5,
                   name + " y");
    }

    private static void AssertEqual(int expected, int actual, string name)
    {
        ++assertions_;
        if (expected != actual)
        {
            throw new Exception(name + ": expected " + expected + ", got " + actual);
        }
    }

    private static void AssertTrue(bool value, string name)
    {
        ++assertions_;
        if (!value)
        {
            throw new Exception(name + ": expected true");
        }
    }

    private static void AssertThrows<TException>(Action action, string name)
        where TException : Exception
    {
        ++assertions_;
        try
        {
            action();
        }
        catch (TException)
        {
            return;
        }
        throw new Exception(name + ": expected " + typeof(TException).Name);
    }
}
