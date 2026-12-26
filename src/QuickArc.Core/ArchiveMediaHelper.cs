namespace QuickArc.Core;

public static class ArchiveMediaHelper
{
    public static readonly HashSet<string> ImageExtensions = new(StringComparer.OrdinalIgnoreCase)
    {
        ".png", ".jpg", ".jpeg", ".bmp", ".gif", ".webp", ".tif", ".tiff", ".ico"
    };

    public static readonly HashSet<string> ArchiveExtensions = new(StringComparer.OrdinalIgnoreCase)
    {
        ".zip", ".7z", ".rar", ".tar", ".gz", ".tgz", ".bz2", ".tbz2",
        ".xz", ".txz", ".zst", ".tzst", ".iso", ".cab", ".wim",
        ".lzma", ".arj", ".lzh", ".rpm", ".deb", ".dmg", ".vhd", ".vhdx",
        ".001", ".r00", ".z01"
    };

    public static bool IsImageEntry(string path)
    {
        if (string.IsNullOrWhiteSpace(path)) return false;
        if (DangerFileGuard.IsDangerousEntry(path)) return false;
        string ext = Path.GetExtension(path);
        return !string.IsNullOrEmpty(ext) && ImageExtensions.Contains(ext);
    }

    public static bool IsArchiveFile(string path)
    {
        if (string.IsNullOrWhiteSpace(path)) return false;
        string lower = path.ToLowerInvariant();
        if (lower.EndsWith(".tar.gz", StringComparison.Ordinal) ||
            lower.EndsWith(".tar.bz2", StringComparison.Ordinal) ||
            lower.EndsWith(".tar.xz", StringComparison.Ordinal) ||
            lower.EndsWith(".tar.zst", StringComparison.Ordinal))
        {
            return true;
        }
        return ArchiveExtensions.Contains(Path.GetExtension(lower));
    }
}

public sealed class NaturalStringComparer : IComparer<string>
{
    public static NaturalStringComparer Instance { get; } = new();

    public int Compare(string? x, string? y)
    {
        if (ReferenceEquals(x, y)) return 0;
        if (x is null) return -1;
        if (y is null) return 1;

        int ix = 0, iy = 0;
        while (ix < x.Length && iy < y.Length)
        {
            bool dx = char.IsDigit(x[ix]);
            bool dy = char.IsDigit(y[iy]);
            if (dx && dy)
            {
                int sx = ix, sy = iy;
                while (ix < x.Length && char.IsDigit(x[ix])) ix++;
                while (iy < y.Length && char.IsDigit(y[iy])) iy++;

                int nx = sx, ny = sy;
                while (nx < ix - 1 && x[nx] == '0') nx++;
                while (ny < iy - 1 && y[ny] == '0') ny++;

                int lenX = ix - nx;
                int lenY = iy - ny;
                if (lenX != lenY) return lenX.CompareTo(lenY);

                for (int k = 0; k < lenX; k++)
                {
                    if (x[nx + k] != y[ny + k])
                        return x[nx + k].CompareTo(y[ny + k]);
                }
                // Break ties like "01" vs "1" deterministically by original digit count
                int rawDiff = (ix - sx).CompareTo(iy - sy);
                if (rawDiff != 0) return rawDiff;
            }
            else
            {
                int cmp = char.ToUpperInvariant(x[ix]).CompareTo(char.ToUpperInvariant(y[iy]));
                if (cmp != 0) return cmp;
                ix++;
                iy++;
            }
        }
        return (x.Length - ix).CompareTo(y.Length - iy);
    }
}
