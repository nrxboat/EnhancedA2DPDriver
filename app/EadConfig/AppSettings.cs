using System.Text.Json;
using System.Text.Json.Serialization;

namespace EadConfig;

/// <summary>
/// App-side persisted preferences.  The driver keeps configuration in memory
/// only, so the app owns persistence and pushes the saved values on startup.
/// </summary>
internal sealed class AppSettings
{
    public string PreferredCodec { get; set; } = "auto";  // auto | sbc | ldac
    public string LdacQuality { get; set; } = "hq";       // hq | sq | mq | abr
    public bool TestTone { get; set; }

    [JsonIgnore]
    public uint PreferredCodecValue => PreferredCodec switch
    {
        "sbc" => 1u,
        "ldac" => 2u,
        _ => 0u,
    };

    [JsonIgnore]
    public uint LdacEqmidValue => LdacQuality switch
    {
        "sq" => 1u,
        "mq" => 2u,
        "abr" => 3u,
        _ => 0u,
    };

    public static string DirectoryPath =>
        Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData),
                     "EAD");

    public static string FilePath => Path.Combine(DirectoryPath, "config.json");

    public static AppSettings Load()
    {
        try
        {
            if (File.Exists(FilePath))
            {
                AppSettings? loaded = JsonSerializer.Deserialize<AppSettings>(File.ReadAllText(FilePath));
                if (loaded != null)
                {
                    loaded.Normalize();
                    return loaded;
                }
            }
        }
        catch
        {
            // A corrupt or unreadable file falls back to defaults.
        }
        return new AppSettings();
    }

    public void Normalize()
    {
        PreferredCodec = PreferredCodec?.ToLowerInvariant() switch
        {
            "sbc" => "sbc",
            "ldac" => "ldac",
            _ => "auto",
        };
        LdacQuality = LdacQuality?.ToLowerInvariant() switch
        {
            "sq" => "sq",
            "mq" => "mq",
            "abr" => "abr",
            _ => "hq",
        };
    }

    public void Save()
    {
        try
        {
            Directory.CreateDirectory(DirectoryPath);
            File.WriteAllText(FilePath,
                JsonSerializer.Serialize(this, new JsonSerializerOptions { WriteIndented = true }));
        }
        catch
        {
            // Persistence is best-effort; the driver has the live values.
        }
    }
}
