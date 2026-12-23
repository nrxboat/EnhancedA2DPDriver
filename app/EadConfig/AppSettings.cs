using System.Text.Json;
using System.Text.Json.Serialization;

namespace EadConfig;

/// <summary>
/// Per-headset preferences.  The driver keeps configuration in memory per
/// A2DP device (each FDO has its own control device), so the app owns
/// persistence and pushes each device's saved values to that device's control
/// device.
/// </summary>
internal sealed class DeviceSettings
{
    public string PreferredCodec { get; set; } = "auto";  // auto | sbc | ldac | lhdc
    public string LdacQuality { get; set; } = "abr";      // hq | sq | mq | abr
    public string LhdcQuality { get; set; } = "auto";     // auto | 400 | 500 | 900 | 1000
    public bool TestTone { get; set; }

    [JsonIgnore]
    public uint PreferredCodecValue => PreferredCodec switch
    {
        "sbc" => 1u,
        "ldac" => 2u,
        "lhdc" => 3u,
        _ => 0u,
    };

    [JsonIgnore]
    public uint LhdcQualityValue => LhdcQuality switch
    {
        "400" => 1u,
        "500" => 2u,
        "900" => 3u,
        "1000" => 4u,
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

    public void Normalize()
    {
        PreferredCodec = PreferredCodec?.ToLowerInvariant() switch
        {
            "sbc" => "sbc",
            "ldac" => "ldac",
            "lhdc" => "lhdc",
            _ => "auto",
        };
        LdacQuality = LdacQuality?.ToLowerInvariant() switch
        {
            "sq" => "sq",
            "mq" => "mq",
            "hq" => "hq",
            "abr" => "abr",
            _ => "abr",
        };
        LhdcQuality = LhdcQuality?.ToLowerInvariant() switch
        {
            "400" => "400",
            "500" => "500",
            "900" => "900",
            "1000" => "1000",
            _ => "auto",
        };
    }
}

/// <summary>
/// App-side persisted preferences.  `Devices` is keyed by the headset's
/// Bluetooth address (12 hex digits); the top-level fields are the legacy
/// single-device settings and serve as the initial fallback for a device that
/// has no entry yet.
/// </summary>
internal sealed class AppSettings
{
    public string? LastDeviceKey { get; set; }
    public Dictionary<string, DeviceSettings> Devices { get; set; } = new();

    // Legacy single-device values (also the fallback for new devices).
    public string PreferredCodec { get; set; } = "auto";  // auto | sbc | ldac | lhdc
    public string LdacQuality { get; set; } = "abr";      // hq | sq | mq | abr
    public string LhdcQuality { get; set; } = "auto";     // auto | 400 | 500 | 900 | 1000
    public bool TestTone { get; set; }

    public DeviceSettings GetDeviceSettings(string key)
    {
        if (!string.IsNullOrEmpty(key) && Devices.TryGetValue(key, out DeviceSettings? saved))
        {
            saved.Normalize();
            return saved;
        }
        var fallback = new DeviceSettings
        {
            PreferredCodec = PreferredCodec,
            LdacQuality = LdacQuality,
            LhdcQuality = LhdcQuality,
            TestTone = TestTone,
        };
        fallback.Normalize();
        return fallback;
    }

    public void SetDeviceSettings(string key, DeviceSettings settings)
    {
        if (string.IsNullOrEmpty(key))
        {
            return;
        }
        settings.Normalize();
        Devices[key] = settings;
        Save();
    }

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
            "lhdc" => "lhdc",
            _ => "auto",
        };
        LdacQuality = LdacQuality?.ToLowerInvariant() switch
        {
            "sq" => "sq",
            "mq" => "mq",
            "hq" => "hq",
            "abr" => "abr",
            _ => "abr",
        };
        LhdcQuality = LhdcQuality?.ToLowerInvariant() switch
        {
            "400" => "400",
            "500" => "500",
            "900" => "900",
            "1000" => "1000",
            _ => "auto",
        };
        Devices ??= new();
        foreach (string key in Devices.Keys.ToList())
        {
            DeviceSettings? settings = Devices[key];
            if (settings == null)
            {
                Devices.Remove(key);
                continue;
            }
            settings.Normalize();
        }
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
