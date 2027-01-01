using System;
using System.Globalization;
using System.Text;

namespace Win10Bridge
{
    // CF_HTML uses byte offsets from the start of the header. The wire carries
    // just the UTF-8 fragment, without the header, SourceURL or terminating NUL.
    internal static class ClipboardHtml
    {
        private const string Header = "Version:1.0\r\nStartHTML:{0:D10}\r\nEndHTML:{1:D10}\r\n"
                                    + "StartFragment:{2:D10}\r\nEndFragment:{3:D10}\r\n";
        private const string Prefix = "<html><head><meta charset=\"utf-8\"></head>"
                                    + "<body><!--StartFragment-->";
        private const string Suffix = "<!--EndFragment--></body></html>";
        private const int MaxHeader = 4096;
        internal const int MaxAllocation = Wire.MaxHtmlBytes + 65536;

        internal static byte[] Encode(byte[] fragment)
        {
            var culture = CultureInfo.InvariantCulture;
            int start = String.Format(culture, Header, 0, 0, 0, 0).Length;
            int first = start + Prefix.Length;
            int last = first + fragment.Length;
            int limit = last + Suffix.Length;
            var bytes = new byte[limit + 1];
            string header = String.Format(culture, Header, start, limit, first, last) + Prefix;
            Encoding.ASCII.GetBytes(header, 0, header.Length, bytes, 0);
            Buffer.BlockCopy(fragment, 0, bytes, first, fragment.Length);
            Encoding.ASCII.GetBytes(Suffix, 0, Suffix.Length, bytes, last);
            return bytes;
        }

        private static bool ReadOffset(string header, string name, ref int after, out int value)
        {
            value = 0;
            int pos = header.IndexOf(name, after, StringComparison.OrdinalIgnoreCase);
            if (pos < 1 || (header[pos - 1] != '\n' && header[pos - 1] != '\r'))
            {
                return false;
            }
            pos += name.Length;
            int end = header.IndexOfAny(new[] { '\r', '\n' }, pos);
            if (end < 0 || !Int32.TryParse(header.Substring(pos, end - pos),
                    NumberStyles.Integer, CultureInfo.InvariantCulture, out value))
            {
                return false;
            }
            after = end + 1;
            if (header[end] == '\r' && after < header.Length && header[after] == '\n')
            {
                ++after;
            }
            return true;
        }

        internal static byte[] Decode(byte[] bytes)
        {
            if (bytes == null || bytes.Length > MaxAllocation)
            {
                return null;
            }
            string header = Encoding.ASCII.GetString(bytes, 0, Math.Min(bytes.Length, MaxHeader));
            int after = 0;
            int start, end, first, last;
            if (!header.StartsWith("Version:", StringComparison.OrdinalIgnoreCase)
                || !ReadOffset(header, "StartHTML:", ref after, out start)
                || !ReadOffset(header, "EndHTML:", ref after, out end)
                || !ReadOffset(header, "StartFragment:", ref after, out first)
                || !ReadOffset(header, "EndFragment:", ref after, out last))
            {
                return null;
            }
            // Both HTML offsets can be -1 when only a fragment is supplied.
            if (first < after || last <= first || last > bytes.Length
                || ((start != -1 || end != -1)
                    && (start < after || start > first || end < last || end > bytes.Length))
                || !Wire.ValidDataContent(Wire.FormatHtml, WireDataStatus.Ok, bytes, first, last - first))
            {
                return null;
            }
            var fragment = new byte[last - first];
            Buffer.BlockCopy(bytes, first, fragment, 0, fragment.Length);
            return fragment;
        }
    }
}
