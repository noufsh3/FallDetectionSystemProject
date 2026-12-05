using FallDetectionSystem.Model;
using FallDetectionSystem.Services.Twin;
using FallDetectionSystem.ViewModel;
using HelixToolkit.Wpf;
using System.Collections.Specialized;
using System.ComponentModel;
using System.Diagnostics;
using System.IO;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Input;
using System.Windows.Media;
using System.Windows.Media.Media3D;
using System.Windows.Threading;

namespace FallDetectionSystem.View.Controls;

/// <summary>
/// Interactive 3D digital twin of Room 1000. Shows the GLB room, the RD-03D radar and its
/// field of view, and up to three people exactly where the ESP32 node reports them (twin
/// metres), coloured by state, with their distance from the radar. The bed (couch) and the
/// chairs / fall zones light up when the node says someone is there.
/// </summary>
public partial class RoomTwinView : UserControl
{
    public static readonly DependencyProperty PeopleProperty = DependencyProperty.Register(
        nameof(People), typeof(IEnumerable<PersonReading>), typeof(RoomTwinView),
        new PropertyMetadata(null, (d, e) => ((RoomTwinView)d).OnPeopleChanged(e)));

    public static readonly DependencyProperty BedLoadTextProperty = DependencyProperty.Register(
        nameof(BedLoadText), typeof(string), typeof(RoomTwinView),
        new PropertyMetadata("", (d, _) => ((RoomTwinView)d).ScheduleUpdate()));

    public static readonly DependencyProperty IsLiveProperty = DependencyProperty.Register(
        nameof(IsLive), typeof(bool), typeof(RoomTwinView),
        new PropertyMetadata(false, (d, _) => ((RoomTwinView)d).UpdateLiveBadge()));

    public static readonly DependencyProperty RadarPoseProperty = DependencyProperty.Register(
        nameof(RadarPose), typeof(RadarPose), typeof(RoomTwinView),
        new PropertyMetadata(null, (d, _) => ((RoomTwinView)d).OnRadarPoseChanged()));

    public IEnumerable<PersonReading>? People
    {
        get => (IEnumerable<PersonReading>?)GetValue(PeopleProperty);
        set => SetValue(PeopleProperty, value);
    }

    public string BedLoadText
    {
        get => (string)GetValue(BedLoadTextProperty);
        set => SetValue(BedLoadTextProperty, value);
    }

    /// <summary>True while the node's .../people messages are arriving.</summary>
    public bool IsLive
    {
        get => (bool)GetValue(IsLiveProperty);
        set => SetValue(IsLiveProperty, value);
    }

    /// <summary>Radar mounting reported by the node; until then room1000.twin.json is used.</summary>
    public RadarPose? RadarPose
    {
        get => (RadarPose?)GetValue(RadarPoseProperty);
        set => SetValue(RadarPoseProperty, value);
    }

    /// <summary>Folder that holds the GLB and room1000.twin.json (copied next to the .exe on build).</summary>
    public static string ModelsFolder => Path.Combine(AppContext.BaseDirectory, "Resources", "Models");

    private static readonly Color SelectionGlow = Color.FromArgb(0x90, 0x2E, 0xC4, 0xFF);
    private static readonly Color FallZoneGlow = Color.FromArgb(0xA0, 0xFF, 0x8A, 0x1E);
    private static readonly Color BedGlow = Color.FromArgb(0x60, 0x45, 0xB7, 0xFF);
    private static readonly Color FallenGlow = Color.FromArgb(0xB0, 0xFF, 0x38, 0x55);

    private RoomTwinConfig _config = new();
    private TwinScene? _scene;
    private readonly Dictionary<GeometryModel3D, TwinObject> _objectByGeometry = [];
    private TwinObject? _selected;
    private readonly Dictionary<TwinObject, Color> _alerted = [];
    private readonly Dictionary<(Material, Color), Material> _highlightCache = [];

    private double _unitsPerMeter = 1;
    private double _floorY;
    private Point3D _sensorPoint;
    private Point3D _sensorFloor;
    private Vector3D _forward = new(1, 0, 0);
    private Vector3D _lateral = new(0, 0, 1);
    private string _poseSource = "";

    private readonly ModelVisual3D _sensorVisual = new();
    private readonly List<PersonMarker> _markers = [];
    private BillboardTextVisual3D? _bedLabel;
    private bool _updatePending;
    private Point _mouseDownPoint;
    private bool _loaded;

    public RoomTwinView()
    {
        InitializeComponent();
        UpdateLiveBadge();
        Loaded += (_, _) =>
        {
            if (!_loaded)
            {
                _loaded = true;
                _ = LoadSceneAsync();
            }
        };
    }

    // ------------------------------------------------------------------ loading

    private async Task LoadSceneAsync()
    {
        ShowMessage("Loading room digital twin…");
        await Dispatcher.Yield(DispatcherPriority.Background);

        string? error = null;
        try
        {
            _config = RoomTwinConfig.Load(ModelsFolder);
        }
        catch (Exception ex)
        {
            _config = new RoomTwinConfig();
            error = $"{RoomTwinConfig.FileName} is invalid ({ex.Message}); using defaults.";
        }

        var modelPath = FindModelFile();
        if (modelPath == null)
        {
            ClearScene();
            ShowMessage($"No room model found.\nPut {RoomTwinConfig.DefaultModelFile} in FallDetectionSystem\\Resources\\Models, rebuild, then press Reload model.");
            return;
        }

        TwinScene scene;
        try
        {
            scene = GlbSceneLoader.Load(modelPath, _config);
        }
        catch (Exception ex)
        {
            Debug.WriteLine($"[TWIN] Failed to load {modelPath}: {ex}");
            ClearScene();
            ShowMessage($"Could not load {Path.GetFileName(modelPath)}:\n{ex.Message}");
            return;
        }

        BuildScene(scene);
        HideMessage();
        _sourceError = error;
        UpdateSourceText();
    }

    private string? _sourceError;

    private void UpdateSourceText()
    {
        if (_scene == null)
        {
            return;
        }

        var bedCount = _scene.Beds.Count();
        var chairCount = _scene.FallZones.Where(z => !z.IsFloorZone).Select(z => z.RoleIndex).Distinct().Count();
        var zoneCount = _scene.FallZones.Count(z => z.IsFloorZone);
        SourceText.Text = $"Model: {_scene.SourceDescription} · bed: {bedCount} · chairs: {chairCount} · fall zones: {zoneCount}"
            + $"\nRadar: {_poseSource}"
            + (bedCount == 0 || chairCount == 0 ? "\n(name nodes 'couch'/'chair' or list them in the config)" : "")
            + (_sourceError != null ? $"\n{_sourceError}" : "");
    }

    private string? FindModelFile()
    {
        if (!Directory.Exists(ModelsFolder))
        {
            return null;
        }

        var configured = Path.Combine(ModelsFolder, _config.ModelFile ?? RoomTwinConfig.DefaultModelFile);
        if (File.Exists(configured))
        {
            return configured;
        }

        return Directory.EnumerateFiles(ModelsFolder, "*.glb").Concat(Directory.EnumerateFiles(ModelsFolder, "*.gltf"))
            .OrderBy(p => p, StringComparer.OrdinalIgnoreCase)
            .FirstOrDefault();
    }

    private void ClearScene()
    {
        _scene = null;
        _selected = null;
        RoomVisual.Content = null;
        TransparentVisual.Content = null;
        OverlayVisual.Children.Clear();
        _markers.Clear();
        SourceText.Text = "";
    }

    private void BuildScene(TwinScene scene)
    {
        _scene = scene;
        _selected = null;
        _alerted.Clear();
        _highlightCache.Clear();
        _objectByGeometry.Clear();
        foreach (var obj in scene.Objects)
        {
            foreach (var geometry in obj.Geometries)
            {
                _objectByGeometry[geometry] = obj;
            }
        }

        RoomVisual.Content = scene.Root;
        TransparentVisual.Content = scene.TransparentRoot;
        OverlayVisual.Children.Clear();
        _markers.Clear();

        var bounds = scene.Bounds.IsEmpty ? new Rect3D(0, 0, 0, 2.91, 3.03, 3.55) : scene.Bounds;
        _floorY = bounds.Y;
        _unitsPerMeter = _config.MetersPerUnit > 0
            ? 1.0 / _config.MetersPerUnit
            : Math.Max(bounds.SizeX, bounds.SizeZ) > 50 ? 100.0 : 1.0;

        OverlayVisual.Children.Add(_sensorVisual);
        PlaceSensor();

        for (var slot = 1; slot <= 3; slot++)
        {
            _markers.Add(new PersonMarker(this, slot));
        }

        _bedLabel = new BillboardTextVisual3D
        {
            Foreground = Brushes.White,
            Background = new SolidColorBrush(Color.FromArgb(0xCC, 0x14, 0x2D, 0x4E)),
            BorderBrush = new SolidColorBrush(Color.FromRgb(0x45, 0xB7, 0xFF)),
            BorderThickness = new Thickness(1),
            Padding = new Thickness(6, 2, 6, 2),
            FontSize = 12,
        };
        if (scene.Beds.Any())
        {
            OverlayVisual.Children.Add(_bedLabel);
        }

        ResetCamera();
        UpdateSelectionText();
        ScheduleUpdate();
    }

    // ------------------------------------------------------------------ radar

    private void OnRadarPoseChanged()
    {
        if (_scene != null)
        {
            PlaceSensor();
            UpdateSourceText();
            ScheduleUpdate();
        }
    }

    /// <summary>Places the radar from the node's pose, or from room1000.twin.json until the node reports it.</summary>
    private void PlaceSensor()
    {
        double x, z, yaw;
        bool flip;
        double? y = null;
        if (RadarPose is { } pose)
        {
            (x, z, yaw, flip) = (pose.X, pose.Z, pose.YawDegrees, pose.FlipX);
            _poseSource = $"x {x:0.00} m, z {z:0.00} m, facing {yaw:0}° (reported by the ESP32 node)";
        }
        else
        {
            var r = _config.Radar;
            var p = r.Position is { Length: 3 } pos ? pos : [1.455, 1.0, 3.55];
            (x, y, z, yaw, flip) = (p[0], p[1], p[2], r.YawDegrees, r.MirrorX);
            _poseSource = $"x {x:0.00} m, z {z:0.00} m, facing {yaw:0}° (from room1000.twin.json until the node reports it)";
        }

        var u = _unitsPerMeter;
        var a = yaw * Math.PI / 180.0;
        _forward = new Vector3D(Math.Cos(a), 0, Math.Sin(a));          // same convention as config.h
        _lateral = new Vector3D(-Math.Sin(a), 0, Math.Cos(a)) * (flip ? -1 : 1);
        _sensorPoint = new Point3D(x * u, y.HasValue ? y.Value * u : _floorY + _config.Radar.MountHeightMeters * u, z * u);
        _sensorFloor = new Point3D(_sensorPoint.X, _floorY, _sensorPoint.Z);

        var group = new Model3DGroup();
        var radar = _config.Radar;

        // field of view on the floor
        var fan = new MeshBuilder(false, false);
        var half = radar.FieldOfViewDegrees / 2 * Math.PI / 180.0;
        const int segments = 32;
        var origin = _sensorFloor + new Vector3D(0, 0.01 * u, 0);
        Vector3D Dir(double t) => _forward * Math.Cos(t) + _lateral * Math.Sin(t);
        for (var i = 0; i < segments; i++)
        {
            var a0 = -half + 2 * half * i / segments;
            var a1 = -half + 2 * half * (i + 1) / segments;
            fan.AddTriangle(origin, origin + Dir(a0) * radar.RangeMeters * u, origin + Dir(a1) * radar.RangeMeters * u);
        }
        var fanMaterial = new DiffuseMaterial(new SolidColorBrush(Color.FromArgb(0x26, 0x45, 0xB7, 0xFF)));
        group.Children.Add(new GeometryModel3D(fan.ToMesh(true), fanMaterial) { BackMaterial = fanMaterial });

        // the sensor itself, with a short arrow showing which way it faces
        var body = new MeshBuilder(false, false);
        body.AddBox(_sensorPoint, 0.10 * u, 0.07 * u, 0.10 * u);
        body.AddArrow(_sensorPoint, _sensorPoint + _forward * 0.35 * u, 0.03 * u);
        group.Children.Add(new GeometryModel3D(body.ToMesh(true), MaterialHelper.CreateMaterial(Color.FromRgb(0xFF, 0x38, 0x55))));
        _sensorVisual.Content = group;

        if (_sensorLabel != null)
        {
            OverlayVisual.Children.Remove(_sensorLabel);
        }
        _sensorLabel = new BillboardTextVisual3D
        {
            Text = "RD-03D",
            Position = _sensorPoint + new Vector3D(0, 0.18 * u, 0),
            Foreground = new SolidColorBrush(Color.FromRgb(0xFF, 0x8A, 0x99)),
            Background = new SolidColorBrush(Color.FromArgb(0xB0, 0x08, 0x15, 0x22)),
            Padding = new Thickness(4, 1, 4, 1),
            FontSize = 11,
        };
        OverlayVisual.Children.Add(_sensorLabel);
    }

    private BillboardTextVisual3D? _sensorLabel;

    // ------------------------------------------------------------------ live updates

    private void OnPeopleChanged(DependencyPropertyChangedEventArgs e)
    {
        if (e.OldValue is IEnumerable<PersonReading> old)
        {
            foreach (var p in old)
            {
                p.PropertyChanged -= Person_PropertyChanged;
            }
            if (e.OldValue is INotifyCollectionChanged oc)
            {
                oc.CollectionChanged -= People_CollectionChanged;
            }
        }

        if (e.NewValue is IEnumerable<PersonReading> people)
        {
            foreach (var p in people)
            {
                p.PropertyChanged += Person_PropertyChanged;
            }
            if (e.NewValue is INotifyCollectionChanged nc)
            {
                nc.CollectionChanged += People_CollectionChanged;
            }
        }

        ScheduleUpdate();
    }

    private void People_CollectionChanged(object? sender, NotifyCollectionChangedEventArgs e)
    {
        foreach (var p in e.OldItems?.OfType<PersonReading>() ?? [])
        {
            p.PropertyChanged -= Person_PropertyChanged;
        }
        foreach (var p in e.NewItems?.OfType<PersonReading>() ?? [])
        {
            p.PropertyChanged += Person_PropertyChanged;
        }
        ScheduleUpdate();
    }

    private void Person_PropertyChanged(object? sender, PropertyChangedEventArgs e) => ScheduleUpdate();

    /// <summary>Coalesces the property changes of one message into a single scene update.</summary>
    private void ScheduleUpdate()
    {
        if (_updatePending)
        {
            return;
        }

        _updatePending = true;
        Dispatcher.BeginInvoke(DispatcherPriority.Render, new Action(() =>
        {
            _updatePending = false;
            UpdateScene();
        }));
    }

    private Point3D ToModel(double x, double z) => new(x * _unitsPerMeter, _floorY, z * _unitsPerMeter);

    private void UpdateScene()
    {
        if (_scene == null)
        {
            return;
        }

        var alerted = new Dictionary<TwinObject, Color>();
        var people = People?.ToList() ?? [];

        foreach (var marker in _markers)
        {
            var person = people.FirstOrDefault(p => p.Slot == marker.Slot);
            if (person is not { IsDetected: true })
            {
                marker.Hide();
                continue;
            }

            marker.Show(person, ToModel(person.X, person.Z));
            foreach (var obj in ObjectsForZone(person.ZoneCode))
            {
                var glow = person.State == "fallen" ? FallenGlow : obj.Role == TwinObjectRole.Bed ? BedGlow : FallZoneGlow;
                if (!alerted.TryGetValue(obj, out var existing) || existing != FallenGlow)
                {
                    alerted[obj] = glow;
                }
            }
        }

        _alerted.Clear();
        foreach (var (obj, glow) in alerted)
        {
            _alerted[obj] = glow;
        }
        foreach (var obj in _scene.Objects.Where(o => o.Role is TwinObjectRole.Bed or TwinObjectRole.FallZone || o == _selected))
        {
            ApplyHighlight(obj);
        }

        UpdateBedLabel();
        UpdateSelectionText();
    }

    /// <summary>The twin objects that belong to one of the node's zone names.</summary>
    private IEnumerable<TwinObject> ObjectsForZone(string zone)
    {
        if (_scene == null || string.IsNullOrEmpty(zone))
        {
            return [];
        }

        if (zone is "bed" or "bed_side")
        {
            return _scene.Beds;
        }

        // "chair_2" or "chair_2_zone" -> chair 2 and its floor patch (fall_zone_2)
        var digits = new string(zone.Where(char.IsDigit).ToArray());
        if (zone.StartsWith("chair", StringComparison.OrdinalIgnoreCase) && int.TryParse(digits, out var n))
        {
            return _scene.FallZones.Where(z => z.RoleIndex == n);
        }

        return [];
    }

    private void UpdateBedLabel()
    {
        if (_bedLabel == null || _scene == null || !_scene.Beds.Any())
        {
            return;
        }

        var bounds = _scene.Beds.Select(b => b.Bounds).Aggregate(Rect3D.Empty, Rect3D.Union);
        _bedLabel.Position = new Point3D(bounds.X + bounds.SizeX / 2, bounds.Y + bounds.SizeY + 0.25 * _unitsPerMeter, bounds.Z + bounds.SizeZ / 2);
        _bedLabel.Text = string.IsNullOrWhiteSpace(BedLoadText) ? "Bed · waiting for load cells" : $"Bed · {BedLoadText}";
    }

    private void ApplyHighlight(TwinObject obj)
    {
        Color? glow = obj == _selected ? SelectionGlow : _alerted.TryGetValue(obj, out var c) ? c : null;

        foreach (var geometry in obj.Geometries)
        {
            var original = obj.OriginalMaterials[geometry];
            var material = original;
            if (glow is { } g)
            {
                if (!_highlightCache.TryGetValue((original, g), out var cached))
                {
                    var group = new MaterialGroup { Children = { original, new EmissiveMaterial(new SolidColorBrush(g)) } };
                    group.Freeze();
                    _highlightCache[(original, g)] = cached = group;
                }
                material = cached;
            }
            if (!ReferenceEquals(geometry.Material, material))
            {
                var hadBack = geometry.BackMaterial != null;
                geometry.Material = material;
                if (hadBack)
                {
                    geometry.BackMaterial = material;
                }
            }
        }
    }

    private void UpdateLiveBadge()
    {
        LiveText.Text = IsLive ? "LIVE" : "WAITING FOR THE ESP32 NODE";
        LiveDot.Fill = new SolidColorBrush(IsLive ? Color.FromRgb(0x43, 0xE6, 0xA0) : Color.FromRgb(0xFF, 0x38, 0x55));
    }

    // ------------------------------------------------------------------ interaction

    private void Viewport_PreviewMouseLeftButtonDown(object sender, MouseButtonEventArgs e) =>
        _mouseDownPoint = e.GetPosition(Viewport);

    private void Viewport_PreviewMouseLeftButtonUp(object sender, MouseButtonEventArgs e)
    {
        var point = e.GetPosition(Viewport);
        if ((point - _mouseDownPoint).Length > 4)
        {
            return; // it was a rotate drag, not a click
        }

        TwinObject? hit = null;
        VisualTreeHelper.HitTest(Viewport.Viewport, null, result =>
        {
            if (result is RayMeshGeometry3DHitTestResult mesh &&
                mesh.ModelHit is GeometryModel3D model &&
                _objectByGeometry.TryGetValue(model, out var obj))
            {
                hit = obj;
                return HitTestResultBehavior.Stop;
            }
            return HitTestResultBehavior.Continue;
        }, new PointHitTestParameters(point));

        var previous = _selected;
        _selected = hit == previous ? null : hit;
        if (previous != null)
        {
            ApplyHighlight(previous);
        }
        if (_selected != null)
        {
            ApplyHighlight(_selected);
        }
        UpdateSelectionText();
    }

    private void UpdateSelectionText()
    {
        if (_selected == null)
        {
            SelectionText.Text = "Click the couch or a chair to inspect it";
            return;
        }

        var b = _selected.Bounds;
        var size = $"{b.SizeX / _unitsPerMeter:0.00} × {b.SizeZ / _unitsPerMeter:0.00} m footprint";
        var nearby = People?
            .Where(p => p.IsDetected && ObjectsForZone(p.ZoneCode).Contains(_selected))
            .Select(p => $"{p.DisplayName} ({PersonReading.StateText(p.State).ToLowerInvariant()})")
            .ToList() ?? [];

        var detail = _selected.Role switch
        {
            TwinObjectRole.Bed => string.IsNullOrWhiteSpace(BedLoadText) ? "Load cells: waiting" : $"Load cells: {BedLoadText}",
            TwinObjectRole.FallZone => "Monitored as a possible fall place",
            _ => $"Node \"{_selected.Name}\"",
        };

        SelectionText.Text = $"{_selected.DisplayName} · {size}\n{detail}"
            + (nearby.Count > 0 ? $" · Here now: {string.Join(", ", nearby)}" : "");
    }

    private void ResetView_Click(object sender, RoutedEventArgs e) => ResetCamera();

    private void TopView_Click(object sender, RoutedEventArgs e)
    {
        var (center, size) = SceneExtent();
        if (Viewport.Camera is PerspectiveCamera camera)
        {
            camera.Position = center + new Vector3D(0, size * 1.25, 0.001);
            camera.LookDirection = center - camera.Position;
            camera.UpDirection = new Vector3D(0, 0, -1);
        }
    }

    private void Reload_Click(object sender, RoutedEventArgs e) => _ = LoadSceneAsync();

    private void ResetCamera()
    {
        var (center, size) = SceneExtent();
        if (Viewport.Camera is PerspectiveCamera camera)
        {
            // look at the room from behind and above the radar, the way the sensor sees it
            var offset = -_forward * size * 0.85 + new Vector3D(0, size * 0.75, 0) + _lateral * size * 0.35;
            camera.Position = center + offset;
            camera.LookDirection = center - camera.Position;
            camera.UpDirection = new Vector3D(0, 1, 0);
        }
    }

    private (Point3D Center, double Size) SceneExtent()
    {
        var b = _scene?.Bounds is { IsEmpty: false } bounds ? bounds : new Rect3D(0, 0, 0, 2.91, 3.03, 3.55);
        var center = new Point3D(b.X + b.SizeX / 2, b.Y + b.SizeY * 0.25, b.Z + b.SizeZ / 2);
        var size = Math.Max(Math.Max(b.SizeX, b.SizeZ), 1e-3);
        return (center, size);
    }

    private void ShowMessage(string message)
    {
        MessageText.Text = message;
        MessageOverlay.Visibility = Visibility.Visible;
    }

    private void HideMessage() => MessageOverlay.Visibility = Visibility.Collapsed;

    // ------------------------------------------------------------------ person marker

    private sealed class PersonMarker
    {
        private readonly RoomTwinView _owner;
        private readonly ModelVisual3D _body = new();
        private readonly TranslateTransform3D _translate = new();
        private readonly Dictionary<(string State, bool Lying), Model3D> _models = [];
        private readonly BillboardTextVisual3D _label;
        private readonly LinesVisual3D _line;
        private readonly Color _slotColor;
        private bool _visible;

        public PersonMarker(RoomTwinView owner, int slot)
        {
            _owner = owner;
            Slot = slot;
            _slotColor = new PersonReading(slot).Color;
            _label = new BillboardTextVisual3D
            {
                Foreground = Brushes.White,
                Background = new SolidColorBrush(Color.FromArgb(0xD0, 0x08, 0x15, 0x22)),
                BorderBrush = new SolidColorBrush(_slotColor),
                BorderThickness = new Thickness(1),
                Padding = new Thickness(6, 2, 6, 2),
                FontSize = 12,
            };
            _line = new LinesVisual3D { Color = _slotColor, Thickness = 1.5 };
        }

        public int Slot { get; }

        private const double SeatTop = 0.45;    // m, height of the couch seat

        private static bool Lying(string state) => state == "fallen";

        /// <summary>A standing figure, a sitting one on the couch, or a lying one when fallen.</summary>
        private Model3D ModelFor(string state)
        {
            var lying = Lying(state);
            if (_models.TryGetValue((state, lying), out var cached))
            {
                return cached;
            }

            var u = _owner._unitsPerMeter;
            var color = PersonReading.StateColor(state);
            var body = new MeshBuilder(true, false);
            if (lying)
            {
                body.AddCylinder(new Point3D(-0.75 * u, 0.18 * u, 0), new Point3D(0.55 * u, 0.18 * u, 0), 0.34 * u, 20);
                body.AddSphere(new Point3D(0.75 * u, 0.18 * u, 0), 0.14 * u, 16, 12);
            }
            else if (state == "on_couch")
            {
                // sitting: upper body above the seat, thighs forward along the seat
                body.AddCylinder(new Point3D(0, 0.02 * u, 0), new Point3D(0, 0.62 * u, 0), 0.30 * u, 20);
                body.AddSphere(new Point3D(0, 0.80 * u, 0), 0.14 * u, 16, 12);
                body.AddCylinder(new Point3D(0, 0.08 * u, 0), new Point3D(0.42 * u, 0.08 * u, 0), 0.14 * u, 12);
            }
            else
            {
                body.AddCylinder(new Point3D(0, 0.05 * u, 0), new Point3D(0, 1.35 * u, 0), 0.34 * u, 20);
                body.AddSphere(new Point3D(0, 1.55 * u, 0), 0.14 * u, 16, 12);
            }
            var material = new MaterialGroup
            {
                Children =
                {
                    new DiffuseMaterial(new SolidColorBrush(color)),
                    new EmissiveMaterial(new SolidColorBrush(Color.FromArgb(0x50, color.R, color.G, color.B))),
                },
            };
            var ring = new MeshBuilder(false, false);
            ring.AddCylinder(new Point3D(0, 0, 0), new Point3D(0, 0.02 * u, 0), 0.9 * u, 32);
            var ringMaterial = new DiffuseMaterial(new SolidColorBrush(Color.FromArgb(0x70, _slotColor.R, _slotColor.G, _slotColor.B)));

            var model = new Model3DGroup
            {
                Children =
                {
                    new GeometryModel3D(body.ToMesh(true), material),
                    new GeometryModel3D(ring.ToMesh(true), ringMaterial) { BackMaterial = ringMaterial },
                },
                Transform = _translate,
            };
            _models[(state, lying)] = model;
            return model;
        }

        public void Show(PersonReading person, Point3D floorPoint)
        {
            var u = _owner._unitsPerMeter;
            _translate.OffsetX = floorPoint.X;
            var sitting = person.State == "on_couch";
            if (sitting)
            {
                floorPoint += new Vector3D(0, SeatTop * u, 0);
            }
            _translate.OffsetY = floorPoint.Y;
            _translate.OffsetZ = floorPoint.Z;
            _body.Content = ModelFor(person.State);
            var lying = Lying(person.State);
            _label.Position = floorPoint + new Vector3D(0, (lying ? 0.8 : sitting ? 1.15 : 1.95) * u, 0);
            _label.Text = $"{person.DisplayName} · {person.DistanceText} · {PersonReading.StateText(person.State)}";
            _line.Points = new Point3DCollection { _owner._sensorPoint, floorPoint + new Vector3D(0, (lying ? 0.2 : sitting ? 0.5 : 1.0) * u, 0) };

            if (!_visible)
            {
                _owner.OverlayVisual.Children.Add(_body);
                _owner.OverlayVisual.Children.Add(_line);
                _owner.OverlayVisual.Children.Add(_label);
                _visible = true;
            }
        }

        public void Hide()
        {
            if (!_visible)
            {
                return;
            }

            _owner.OverlayVisual.Children.Remove(_body);
            _owner.OverlayVisual.Children.Remove(_line);
            _owner.OverlayVisual.Children.Remove(_label);
            _visible = false;
        }
    }
}
