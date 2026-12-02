using System.IO;
using System.Text.Json;
using System.Text.Json.Serialization;

namespace FallDetectionSystem.Services.Twin;

/// <summary>
/// Settings for the Room 1000 digital twin, read from Resources/Models/room1000.twin.json.
/// Every field is optional; defaults suit a GLB modelled in metres with a couch and two chairs.
/// </summary>
public sealed class RoomTwinConfig
{
    public const string FileName = "room1000.twin.json";
    public const string DefaultModelFile = "room_digital_twin.glb";

    /// <summary>GLB file name inside the Models folder. If missing, the first *.glb there is used.</summary>
    public string ModelFile { get; set; } = DefaultModelFile;

    /// <summary>Size of one model unit in metres. 0 = auto (metres, or centimetres for very large models).</summary>
    public double MetersPerUnit { get; set; }

    /// <summary>Exact node names to treat as the bed (the couch with the load cells). Overrides keywords.</summary>
    public List<string> BedNodeNames { get; set; } = [];

    /// <summary>Exact node names to treat as possible fall places. Overrides keywords.</summary>
    public List<string> FallZoneNodeNames { get; set; } = [];

    public List<string> BedKeywords { get; set; } = ["couch", "sofa", "bed", "settee"];
    public List<string> FallZoneKeywords { get; set; } = ["chair", "fall_zone", "stool", "seat"];
    public List<string> SensorKeywords { get; set; } = ["radar", "rd03", "rd-03", "sensor"];

    /// <summary>A person within this distance (floor plane) of the bed or a chair is reported as "at" it.</summary>
    public double ProximityMeters { get; set; } = 0.5;

    public RadarPlacement Radar { get; set; } = new();

    public static RoomTwinConfig Load(string folder)
    {
        var path = Path.Combine(folder, FileName);
        if (!File.Exists(path))
        {
            return new RoomTwinConfig();
        }

        var options = new JsonSerializerOptions
        {
            PropertyNameCaseInsensitive = true,
            ReadCommentHandling = JsonCommentHandling.Skip,
            AllowTrailingCommas = true,
        };

        return JsonSerializer.Deserialize<RoomTwinConfig>(File.ReadAllText(path), options) ?? new RoomTwinConfig();
    }
}

public sealed class RadarPlacement
{
    /// <summary>
    /// Fallback sensor position [x, y, z] in twin metres, used only until the ESP32 node reports its
    /// pose on .../people (the node's config.h is the real source).
    /// </summary>
    public double[]? Position { get; set; }

    /// <summary>
    /// Direction the sensor faces, same convention as the node's RADAR_YAW_DEG: measured on the floor
    /// plan from +X toward +Z (0 = +X, 90 = +Z, 180 = -X, 270 = -Z).
    /// </summary>
    public double YawDegrees { get; set; } = 270;

    /// <summary>Mount height above the floor, used only when Position is not given.</summary>
    public double MountHeightMeters { get; set; } = 1.0;

    /// <summary>Flip the radar X axis if people appear mirrored left/right in the twin.</summary>
    public bool MirrorX { get; set; }

    [JsonPropertyName("rangeMeters")]
    public double RangeMeters { get; set; } = 6.0;

    [JsonPropertyName("fieldOfViewDegrees")]
    public double FieldOfViewDegrees { get; set; } = 120.0;
}
