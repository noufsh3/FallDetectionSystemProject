using System.Diagnostics;
using System.IO;
using System.Numerics;
using System.Windows;
using System.Windows.Media;
using System.Windows.Media.Imaging;
using System.Windows.Media.Media3D;
using SharpGLTF.Schema2;
using Material = System.Windows.Media.Media3D.Material;

namespace FallDetectionSystem.Services.Twin;

public enum TwinObjectRole
{
    Structure,
    Bed,
    FallZone,
    Sensor,
}

/// <summary>A named, clickable part of the room (the couch, a chair, a wall...).</summary>
public sealed class TwinObject
{
    public TwinObject(string name, TwinObjectRole role)
    {
        Name = name;
        Role = role;
    }

    public string Name { get; }

    /// <summary>A fall zone drawn as a floor patch (e.g. "fall_zone_1_…") rather than the chair itself.</summary>
    public bool IsFloorZone => Role == TwinObjectRole.FallZone && Name.Contains("zone", StringComparison.OrdinalIgnoreCase);
    public TwinObjectRole Role { get; set; }

    /// <summary>1-based number among objects of the same role (Chair 1, Chair 2).</summary>
    public int RoleIndex { get; set; }

    public Rect3D Bounds { get; set; } = Rect3D.Empty;
    public List<GeometryModel3D> Geometries { get; } = [];
    public Dictionary<GeometryModel3D, Material> OriginalMaterials { get; } = [];

    public string DisplayName => Role switch
    {
        TwinObjectRole.Bed => "Bed (couch with load cells)",
        TwinObjectRole.FallZone => IsFloorZone
            ? $"Fall zone {RoleIndex} (floor around chair {RoleIndex})"
            : $"Chair {RoleIndex} – possible fall place",
        TwinObjectRole.Sensor => "RD-03D radar",
        _ => Name,
    };
}

public sealed class TwinScene
{
    /// <summary>Opaque geometry (room scan, walls, floor).</summary>
    public Model3DGroup Root { get; } = new();

    /// <summary>
    /// Semi-transparent geometry (bed / chair / fall-zone volumes). Rendered after the people markers,
    /// because WPF does not sort transparent surfaces and would otherwise hide people standing inside them.
    /// </summary>
    public Model3DGroup TransparentRoot { get; } = new();
    public List<TwinObject> Objects { get; } = [];
    public Rect3D Bounds { get; set; } = Rect3D.Empty;
    public string SourceDescription { get; set; } = "";

    public IEnumerable<TwinObject> Beds => Objects.Where(o => o.Role == TwinObjectRole.Bed);
    public IEnumerable<TwinObject> FallZones => Objects.Where(o => o.Role == TwinObjectRole.FallZone);
    public TwinObject? Sensor => Objects.FirstOrDefault(o => o.Role == TwinObjectRole.Sensor);
}

/// <summary>Reads a .glb/.gltf file with SharpGLTF and converts it to WPF 3D geometry.</summary>
public static class GlbSceneLoader
{
    public static TwinScene Load(string path, RoomTwinConfig config)
    {
        var model = ModelRoot.Load(path);
        var scene = new TwinScene { SourceDescription = Path.GetFileName(path) };
        var groups = new Dictionary<Node, TwinObject>();
        var textureCache = new Dictionary<int, Brush?>();

        IEnumerable<Node> roots = model.DefaultScene?.VisualChildren ?? model.LogicalNodes.Where(n => n.VisualParent == null);
        foreach (var root in roots)
        {
            Visit(root);
        }

        void Visit(Node node)
        {
            if (node.Mesh != null)
            {
                var owner = FindOwner(node, config, groups, scene);
                AddMesh(node, owner, scene, textureCache);
            }

            foreach (var child in node.VisualChildren)
            {
                Visit(child);
            }
        }

        NumberRoles(scene);
        return scene;
    }

    private static void NumberRoles(TwinScene scene)
    {
        foreach (var role in Enum.GetValues<TwinObjectRole>())
        {
            var index = 1;
            foreach (var obj in scene.Objects.Where(o => o.Role == role))
            {
                // "chair_1_small_desk" and "fall_zone_1_small_desk" share number 1.
                var match = System.Text.RegularExpressions.Regex.Match(obj.Name, @"(?<![0-9])([0-9]{1,2})(?![0-9])");
                obj.RoleIndex = role == TwinObjectRole.FallZone && match.Success ? int.Parse(match.Value) : index;
                index++;
            }
        }
    }

    /// <summary>
    /// Finds the object a mesh node belongs to. The nearest ancestor (or the node itself) whose name matches
    /// a bed/chair/sensor name owns the mesh, so a chair built from several parts is one object.
    /// </summary>
    private static TwinObject FindOwner(Node node, RoomTwinConfig config, Dictionary<Node, TwinObject> groups, TwinScene scene)
    {
        for (var current = node; current != null; current = current.VisualParent)
        {
            var role = Classify(current.Name, config, exactOnly: false);
            if (role == TwinObjectRole.Structure && current == node)
            {
                role = Classify(node.Mesh?.Name, config, exactOnly: false);
            }

            if (role != TwinObjectRole.Structure)
            {
                return GetOrCreate(current, role);
            }
        }

        return GetOrCreate(node, TwinObjectRole.Structure);

        TwinObject GetOrCreate(Node key, TwinObjectRole role)
        {
            if (!groups.TryGetValue(key, out var obj))
            {
                var name = !string.IsNullOrWhiteSpace(key.Name) ? key.Name
                    : !string.IsNullOrWhiteSpace(key.Mesh?.Name) ? key.Mesh!.Name
                    : $"Node {key.LogicalIndex}";
                obj = new TwinObject(name, role);
                groups[key] = obj;
                scene.Objects.Add(obj);
            }

            return obj;
        }
    }

    private static TwinObjectRole Classify(string? name, RoomTwinConfig config, bool exactOnly)
    {
        if (string.IsNullOrWhiteSpace(name))
        {
            return TwinObjectRole.Structure;
        }

        if (config.BedNodeNames.Any(n => string.Equals(n, name, StringComparison.OrdinalIgnoreCase)))
        {
            return TwinObjectRole.Bed;
        }

        if (config.FallZoneNodeNames.Any(n => string.Equals(n, name, StringComparison.OrdinalIgnoreCase)))
        {
            return TwinObjectRole.FallZone;
        }

        if (exactOnly)
        {
            return TwinObjectRole.Structure;
        }

        // When explicit names are configured, keywords for that role are not used.
        if (config.BedNodeNames.Count == 0 && ContainsAny(name, config.BedKeywords))
        {
            return TwinObjectRole.Bed;
        }

        if (config.FallZoneNodeNames.Count == 0 && ContainsAny(name, config.FallZoneKeywords))
        {
            return TwinObjectRole.FallZone;
        }

        return ContainsAny(name, config.SensorKeywords) ? TwinObjectRole.Sensor : TwinObjectRole.Structure;
    }

    private static bool ContainsAny(string name, IEnumerable<string> keywords) =>
        keywords.Any(k => name.Contains(k, StringComparison.OrdinalIgnoreCase));

    private static void AddMesh(Node node, TwinObject owner, TwinScene scene, Dictionary<int, Brush?> textureCache)
    {
        var world = node.WorldMatrix;

        foreach (var primitive in node.Mesh.Primitives)
        {
            if (primitive.DrawPrimitiveType is not (PrimitiveType.TRIANGLES or PrimitiveType.TRIANGLE_STRIP or PrimitiveType.TRIANGLE_FAN))
            {
                continue;
            }

            var positionAccessor = primitive.GetVertexAccessor("POSITION");
            if (positionAccessor == null)
            {
                continue;
            }

            var positions = positionAccessor.AsVector3Array();
            var normals = primitive.GetVertexAccessor("NORMAL")?.AsVector3Array();
            var uvs = primitive.GetVertexAccessor("TEXCOORD_0")?.AsVector2Array();

            var mesh = new MeshGeometry3D();
            var points = new Point3DCollection(positions.Count);
            foreach (var p in positions)
            {
                var t = Vector3.Transform(p, world);
                points.Add(new Point3D(t.X, t.Y, t.Z));
            }
            mesh.Positions = points;

            if (normals != null && normals.Count == positions.Count)
            {
                var normalCollection = new Vector3DCollection(normals.Count);
                foreach (var n in normals)
                {
                    var t = Vector3.Normalize(Vector3.TransformNormal(n, world));
                    normalCollection.Add(new Vector3D(t.X, t.Y, t.Z));
                }
                mesh.Normals = normalCollection;
            }

            var material = primitive.Material;
            var brush = CreateBrush(material, textureCache, out var usesTexture);
            if (usesTexture && uvs != null && uvs.Count == positions.Count)
            {
                var uvCollection = new PointCollection(uvs.Count);
                foreach (var uv in uvs)
                {
                    uvCollection.Add(new Point(uv.X, uv.Y));
                }
                mesh.TextureCoordinates = uvCollection;
            }
            else if (usesTexture)
            {
                brush = CreateColorBrush(material);
            }

            var indices = new Int32Collection();
            foreach (var (a, b, c) in primitive.GetTriangleIndices())
            {
                indices.Add(a);
                indices.Add(b);
                indices.Add(c);
            }
            mesh.TriangleIndices = indices;
            mesh.Freeze();

            Material wpfMaterial = new DiffuseMaterial(brush);
            if (material?.FindChannel("Emissive") is { } emissive)
            {
                var factor = SafeColor(emissive);
                if (factor.X + factor.Y + factor.Z > 0.01f && emissive.Texture == null)
                {
                    wpfMaterial = new MaterialGroup
                    {
                        Children = { wpfMaterial, new EmissiveMaterial(new SolidColorBrush(ToColor(factor, 1f))) },
                    };
                }
            }

            // Honour glTF single-sided faces: the walls and ceiling face inwards, so from outside the room
            // the near walls and the ceiling are culled and you get a "dollhouse" view inside.
            var geometry = new GeometryModel3D(mesh, wpfMaterial)
            {
                BackMaterial = material?.DoubleSided == true ? wpfMaterial : null,
            };
            owner.Geometries.Add(geometry);
            owner.OriginalMaterials[geometry] = wpfMaterial;
            owner.Bounds = Rect3D.Union(owner.Bounds, mesh.Bounds);
            scene.Bounds = Rect3D.Union(scene.Bounds, mesh.Bounds);
            (material?.Alpha == AlphaMode.BLEND ? scene.TransparentRoot : scene.Root).Children.Add(geometry);
        }
    }

    private static Brush CreateBrush(SharpGLTF.Schema2.Material? material, Dictionary<int, Brush?> cache, out bool usesTexture)
    {
        usesTexture = false;
        var channel = material?.FindChannel("BaseColor") ?? material?.FindChannel("Diffuse");
        var image = channel?.Texture?.PrimaryImage;
        if (image == null)
        {
            return CreateColorBrush(material);
        }

        if (!cache.TryGetValue(image.LogicalIndex, out var brush))
        {
            brush = TryDecodeTexture(image);
            cache[image.LogicalIndex] = brush;
        }

        if (brush == null)
        {
            return CreateColorBrush(material);
        }

        usesTexture = true;
        if (material!.Alpha == AlphaMode.BLEND)
        {
            var color = SafeColor(channel!.Value);
            if (color.W < 0.999f)
            {
                brush = brush.CloneCurrentValue();
                brush.Opacity = color.W;
                brush.Freeze();
            }
        }

        return brush;
    }

    private static Brush? TryDecodeTexture(SharpGLTF.Schema2.Image image)
    {
        try
        {
            var content = image.Content;
            if (!content.IsPng && !content.IsJpg)
            {
                Debug.WriteLine($"[TWIN] Texture {image.LogicalIndex} uses {content.MimeType}; using base colour instead.");
                return null;
            }

            var bitmap = new BitmapImage();
            using (var stream = new MemoryStream(content.Content.ToArray()))
            {
                bitmap.BeginInit();
                bitmap.CacheOption = BitmapCacheOption.OnLoad;
                bitmap.StreamSource = stream;
                bitmap.EndInit();
            }
            bitmap.Freeze();

            var brush = new ImageBrush(bitmap)
            {
                ViewportUnits = BrushMappingMode.Absolute,
                Viewport = new Rect(0, 0, 1, 1),
                TileMode = TileMode.Tile,
            };
            brush.Freeze();
            return brush;
        }
        catch (Exception ex)
        {
            Debug.WriteLine($"[TWIN] Could not decode texture {image.LogicalIndex}: {ex.Message}");
            return null;
        }
    }

    private static Brush CreateColorBrush(SharpGLTF.Schema2.Material? material)
    {
        var channel = material?.FindChannel("BaseColor") ?? material?.FindChannel("Diffuse");
        var color = channel is { } c ? SafeColor(c) : new Vector4(0.8f, 0.8f, 0.8f, 1f);
        var alpha = material?.Alpha == AlphaMode.BLEND ? color.W : 1f;
        var brush = new SolidColorBrush(ToColor(color, alpha));
        brush.Freeze();
        return brush;
    }

    private static Vector4 SafeColor(MaterialChannel channel)
    {
        try
        {
            return channel.Color;
        }
        catch (Exception)
        {
            return Vector4.One;
        }
    }

    /// <summary>glTF colours are linear; WPF brushes expect sRGB.</summary>
    private static Color ToColor(Vector4 linear, float alpha)
    {
        static byte ToSrgb(float v)
        {
            v = Math.Clamp(v, 0f, 1f);
            var s = v <= 0.0031308f ? v * 12.92f : 1.055f * MathF.Pow(v, 1f / 2.4f) - 0.055f;
            return (byte)Math.Round(s * 255f);
        }

        return Color.FromArgb((byte)Math.Round(Math.Clamp(alpha, 0f, 1f) * 255f), ToSrgb(linear.X), ToSrgb(linear.Y), ToSrgb(linear.Z));
    }
}
