using System.Text.Json;

namespace QuickArc.Core;

public sealed class AppSettings
{
    public bool PasswordVaultEnabled { get; set; } = false;
    public bool OpenFolderAfterExtract { get; set; } = false;
    public string LastCreateFormat { get; set; } = "zip";
    public string LastCreateLevel { get; set; } = "normal";
    public string LastZipEncryption { get; set; } = "zipcrypto";
    public bool LastSolid { get; set; } = true;
    public string ConflictPolicy { get; set; } = "overwrite"; // overwrite | skip | rename
    public string Theme { get; set; } = "system"; // system | light | dark

    public static string DefaultPath => Path.Combine(
        Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData),
        "QuickArc",
        "settings.json");

    public static AppSettings Load(string? path = null)
    {
        string target = path ?? DefaultPath;
        if (!File.Exists(target)) return new AppSettings();
        try
        {
            return JsonSerializer.Deserialize<AppSettings>(File.ReadAllText(target)) ?? new AppSettings();
        }
        catch
        {
            return new AppSettings();
        }
    }

    public void Save(string? path = null)
    {
        string target = path ?? DefaultPath;
        Directory.CreateDirectory(Path.GetDirectoryName(target)!);
        File.WriteAllText(target, JsonSerializer.Serialize(this, new JsonSerializerOptions { WriteIndented = true }));
    }
}
