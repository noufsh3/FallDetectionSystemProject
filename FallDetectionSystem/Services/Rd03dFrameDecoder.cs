namespace FallDetectionSystem.Services;

public sealed record Rd03dTarget(
    int XMillimeters,
    int YMillimeters,
    int SpeedCentimetersPerSecond,
    int DistanceMillimeters)
{
    public double CalculatedDistanceMillimeters =>
        Math.Sqrt((double)XMillimeters * XMillimeters + (double)YMillimeters * YMillimeters);

    public double AngleDegrees =>
        Math.Atan2(XMillimeters, -YMillimeters) * 180.0 / Math.PI;
}

public sealed record Rd03dReport(IReadOnlyList<Rd03dTarget> Targets);

public sealed class Rd03dFrameDecoder
{
    private static ReadOnlySpan<byte> Header => [0xAA, 0xFF, 0x03, 0x00];
    private static ReadOnlySpan<byte> Footer => [0x55, 0xCC];
    private const int FrameLength = 30;

    private readonly List<byte> _buffer = [];

    public IReadOnlyList<Rd03dReport> Append(ReadOnlySpan<byte> bytes)
    {
        foreach (var value in bytes)
        {
            _buffer.Add(value);
        }

        var reports = new List<Rd03dReport>();
        while (AlignToHeader())
        {
            if (_buffer.Count < FrameLength)
            {
                break;
            }

            if (_buffer[FrameLength - 2] != Footer[0] ||
                _buffer[FrameLength - 1] != Footer[1])
            {
                _buffer.RemoveAt(0);
                continue;
            }

            reports.Add(ParseFrame(_buffer));
            _buffer.RemoveRange(0, FrameLength);
        }

        return reports;
    }

    private bool AlignToHeader()
    {
        var headerIndex = FindHeader();
        if (headerIndex >= 0)
        {
            if (headerIndex > 0)
            {
                _buffer.RemoveRange(0, headerIndex);
            }

            return true;
        }

        var keepCount = 0;
        for (var length = Math.Min(Header.Length - 1, _buffer.Count); length > 0; length--)
        {
            var matches = true;
            for (var i = 0; i < length; i++)
            {
                if (_buffer[_buffer.Count - length + i] != Header[i])
                {
                    matches = false;
                    break;
                }
            }

            if (matches)
            {
                keepCount = length;
                break;
            }
        }

        if (_buffer.Count > keepCount)
        {
            _buffer.RemoveRange(0, _buffer.Count - keepCount);
        }

        return false;
    }

    private int FindHeader()
    {
        for (var i = 0; i <= _buffer.Count - Header.Length; i++)
        {
            var matches = true;
            for (var j = 0; j < Header.Length; j++)
            {
                if (_buffer[i + j] != Header[j])
                {
                    matches = false;
                    break;
                }
            }

            if (matches)
            {
                return i;
            }
        }

        return -1;
    }

    private static Rd03dReport ParseFrame(IReadOnlyList<byte> frame)
    {
        var targets = new List<Rd03dTarget>(3);
        for (var offset = Header.Length; offset < FrameLength - Footer.Length; offset += 8)
        {
            var distance = (ushort)(frame[offset + 6] | (frame[offset + 7] << 8));
            if (distance == 0)
            {
                continue;
            }

            targets.Add(new Rd03dTarget(
                DecodeSignedMagnitude(frame, offset),
                DecodeSignedMagnitude(frame, offset + 2),
                DecodeSignedMagnitude(frame, offset + 4),
                distance));
        }

        return new Rd03dReport(targets);
    }

    private static int DecodeSignedMagnitude(IReadOnlyList<byte> frame, int offset)
    {
        var raw = (ushort)(frame[offset] | (frame[offset + 1] << 8));
        var magnitude = raw & 0x7FFF;
        return (raw & 0x8000) == 0 ? magnitude : -magnitude;
    }
}
