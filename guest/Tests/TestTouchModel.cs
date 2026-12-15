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
        InvalidScreenRectanglesAreRejected();
        InvalidWirePacketsAreRejected();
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
