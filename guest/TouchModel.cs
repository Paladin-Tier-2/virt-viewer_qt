using System;

namespace Win10Bridge
{
    public struct ScreenRect
    {
        public ScreenRect(int x, int y, int width, int height) : this()
        {
            if (width < 9)
            {
                throw new ArgumentOutOfRangeException("width");
            }
            if (height < 9)
            {
                throw new ArgumentOutOfRangeException("height");
            }
            if ((long)x + width - 1 > Int32.MaxValue)
            {
                throw new ArgumentOutOfRangeException("x");
            }
            if ((long)y + height - 1 > Int32.MaxValue)
            {
                throw new ArgumentOutOfRangeException("y");
            }

            X = x;
            Y = y;
            Width = width;
            Height = height;
        }

        public int X { get; private set; }
        public int Y { get; private set; }
        public int Width { get; private set; }
        public int Height { get; private set; }

        public bool IsValid
        {
            get
            {
                return Width >= 9 && Height >= 9
                    && (long)X + Width - 1 <= Int32.MaxValue
                    && (long)Y + Height - 1 <= Int32.MaxValue;
            }
        }
    }

    public struct TouchPoint
    {
        public TouchPoint(int x, int y) : this()
        {
            X = x;
            Y = y;
        }

        public int X { get; private set; }
        public int Y { get; private set; }
    }

    public struct TouchPair
    {
        public TouchPair(TouchPoint first, TouchPoint second) : this()
        {
            First = first;
            Second = second;
        }

        public TouchPoint First { get; private set; }
        public TouchPoint Second { get; private set; }
    }

    public sealed class TouchModel
    {
        private const double ScreenMargin = 4.0;
        private bool active_;
        private double anchorX_;
        private double anchorY_;
        private double panX_;
        private double panY_;
        private double baseRadius_;
        private TouchPair contacts_;

        public bool Active
        {
            get { return active_; }
        }

        public TouchPair Begin(float anchorX, float anchorY, ScreenRect screenRect)
        {
            if (active_)
            {
                throw new InvalidOperationException("Touch gesture is already active");
            }
            EnsureScreenRect(screenRect);
            if (Single.IsNaN(anchorX) || Single.IsInfinity(anchorX))
            {
                throw new ArgumentOutOfRangeException("anchorX");
            }
            if (Single.IsNaN(anchorY) || Single.IsInfinity(anchorY))
            {
                throw new ArgumentOutOfRangeException("anchorY");
            }

            active_ = true;
            anchorX_ = anchorX;
            anchorY_ = anchorY;
            panX_ = 0.0;
            panY_ = 0.0;
            double minDimension = Math.Min(screenRect.Width, screenRect.Height);
            baseRadius_ = Clamp(minDimension * 0.08, 40.0, 120.0);
            contacts_ = MakeContacts(baseRadius_, screenRect);
            return contacts_;
        }

        public TouchPair Update(float dx, float dy, float scale, ScreenRect screenRect)
        {
            EnsureActive();
            if (Single.IsNaN(dx) || Single.IsInfinity(dx))
            {
                throw new ArgumentOutOfRangeException("dx");
            }
            if (Single.IsNaN(dy) || Single.IsInfinity(dy))
            {
                throw new ArgumentOutOfRangeException("dy");
            }
            if (Single.IsNaN(scale) || Single.IsInfinity(scale) || scale <= 0.0f)
            {
                throw new ArgumentOutOfRangeException("scale");
            }
            EnsureScreenRect(screenRect);

            panX_ += dx;
            panY_ += dy;
            double minDimension = Math.Min(screenRect.Width, screenRect.Height);
            double radius = Clamp(baseRadius_ * scale, 12.0, minDimension * 0.45);
            contacts_ = MakeContacts(radius, screenRect);
            return contacts_;
        }

        public TouchPair End()
        {
            return Finish();
        }

        public TouchPair Cancel()
        {
            return Finish();
        }

        private TouchPair Finish()
        {
            EnsureActive();
            TouchPair finalContacts = contacts_;
            active_ = false;
            anchorX_ = 0.0;
            anchorY_ = 0.0;
            panX_ = 0.0;
            panY_ = 0.0;
            baseRadius_ = 0.0;
            contacts_ = new TouchPair();
            return finalContacts;
        }

        private TouchPair MakeContacts(double radius, ScreenRect screenRect)
        {
            double centerX = anchorX_ + panX_;
            double centerY = anchorY_ + panY_;
            return new TouchPair(
                new TouchPoint(
                    ClampCoordinate(centerX - radius, screenRect.X,
                                    screenRect.Width),
                    ClampCoordinate(centerY, screenRect.Y, screenRect.Height)),
                new TouchPoint(
                    ClampCoordinate(centerX + radius, screenRect.X,
                                    screenRect.Width),
                    ClampCoordinate(centerY, screenRect.Y, screenRect.Height)));
        }

        private static int ClampCoordinate(double value, int origin, int extent)
        {
            double minimum = origin + ScreenMargin;
            double maximum = (double)origin + extent - 1.0 - ScreenMargin;
            double clamped = Clamp(value, minimum, maximum);
            return checked((int)Math.Round(clamped, MidpointRounding.AwayFromZero));
        }

        private static void EnsureScreenRect(ScreenRect screenRect)
        {
            if (!screenRect.IsValid)
            {
                throw new ArgumentOutOfRangeException("screenRect");
            }
        }

        private static double Clamp(double value, double minimum, double maximum)
        {
            return Math.Max(minimum, Math.Min(value, maximum));
        }

        private void EnsureActive()
        {
            if (!active_)
            {
                throw new InvalidOperationException("Touch gesture is not active");
            }
        }
    }
}
