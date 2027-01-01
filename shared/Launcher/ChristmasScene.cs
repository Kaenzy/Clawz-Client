using System.Windows;
using System.Windows.Controls;
using System.Windows.Media;
using System.Windows.Media.Imaging;
using System.Windows.Media.Media3D;

namespace ClawzLauncher;

/// <summary>From December 1 to January 6: the cat with a Santa hat in front of a picture (Art\christmas). The picture stands
/// still and the window paints it as its background; only the cat's head moves.</summary>
public sealed class ChristmasScene : CatView
{
    // Camera, place and size are those of Art\christmas\christmas_scene.py, so the cat stands on its shadow.
    private const double PictureWidth = 734, PictureHeight = 532, Focal = 1020;
    private static readonly Rect Part = new(122, 34, 256, 404);
    private readonly ModelVisual3D behind = new();
    private static readonly Point Face = new(191, 155); // in the picture

    internal static bool IsSeason(DateTime day) => day.Month == 12 || day is { Month: 1, Day: <= 6 };
    internal static bool Shown => IsSeason(DateTime.Now) && Preferences.Christmas;

    public ChristmasScene()
    {
        var viewport = new Viewport3D
        {
            Width = PictureWidth, Height = PictureHeight, IsHitTestVisible = false,
            Camera = new PerspectiveCamera(new Point3D(0,1.18,7), new Vector3D(0,-.16,-7), new Vector3D(0,1,0), 360/Math.PI*Math.Atan(PictureWidth/2/Focal))
        };
        viewport.Children.Add(new ModelVisual3D { Content=world });
        viewport.Children.Add(behind);
        // Only the part where the cat can be: less to draw.
        Canvas.SetLeft(viewport, -Part.X); Canvas.SetTop(viewport, -Part.Y);
        var part = new Canvas { Width=Part.Width, Height=Part.Height, ClipToBounds=true, Children={viewport} };
        Canvas.SetLeft(part, Part.X); Canvas.SetTop(part, Part.Y);
        Children.Add(new Viewbox { Child=new Canvas { Width=PictureWidth, Height=PictureHeight, Children={part} }, Stretch=Stretch.UniformToFill });
    }

    /// <summary>The picture for the window's background, in the size this screen needs, so that it isn't scaled again whenever
    /// something is drawn over it. The piece behind the cat is in the 3D scene as well: Windows only smooths the cat's edges
    /// correctly against something solid, over a transparent scene they get bright dots on the snow.</summary>
    internal ImageBrush Picture()
    {
        var picture = new BitmapImage();
        picture.BeginInit();
        picture.UriSource = new Uri("pack://application:,,,/ClawzLauncher;component/Art/Christmas.jpg");
        picture.DecodePixelWidth = (int)Math.Ceiling(PictureWidth*VisualTreeHelper.GetDpi(this).DpiScaleX);
        picture.CacheOption = BitmapCacheOption.OnLoad;
        picture.EndInit();
        picture.Freeze();

        const double distance = 11; // from the camera, behind the cat
        var forward = new Vector3D(0,-.16,-7); forward.Normalize();
        var right = new Vector3D(1,0,0)*(distance*PictureWidth/2/Focal);
        var up = Vector3D.CrossProduct(new Vector3D(1,0,0), forward)*(distance*PictureHeight/2/Focal);
        var middle = new Point3D(0,1.18,7)+forward*distance;
        var plane = new MeshGeometry3D
        {
            Positions = [middle-right+up, middle-right-up, middle+right-up, middle+right+up],
            TextureCoordinates = [new(0,0), new(0,1), new(1,1), new(1,0)], TriangleIndices = [0,1,2, 0,2,3]
        };
        var light = new MaterialGroup { Children = { new DiffuseMaterial(Brushes.Black), new EmissiveMaterial(new ImageBrush(picture) { ViewportUnits=BrushMappingMode.Absolute }) } };
        if (!DrawnByProcessor) behind.Content = new GeometryModel3D(plane, light); // it doesn't smooth edges at all

        var brush = new ImageBrush(picture) { Stretch=Stretch.UniformToFill };
        brush.Freeze();
        return brush;
    }

    /// <summary>The evening, a light from the front, the tree from the right, the sky from above.</summary>
    protected override Light[] Lights(bool white) =>
    [
        new AmbientLight(Color.FromRgb(120,117,138)), new DirectionalLight(Color.FromRgb(94,92,94), new Vector3D(.35,-.55,-1)),
        new DirectionalLight(Color.FromRgb(48,33,18), new Vector3D(-1,-.05,-.45)), new DirectionalLight(Color.FromRgb(26,26,46), new Vector3D(0,-1,0))
    ];

    protected override void Dress(Model3DGroup head) => head.Children.Add((Model3DGroup)Art("SantaHat")["Hat"]);

    protected override void Place(Model3DGroup cat)
    {
        const double scale = .103376;
        var pose = new Transform3DGroup();
        pose.Children.Add(new ScaleTransform3D(scale, scale, scale));
        pose.Children.Add(new RotateTransform3D(new AxisAngleRotation3D(new Vector3D(0,1,0), -20)));
        pose.Children.Add(new TranslateTransform3D(-.74149, .22091, .37309));
        cat.Transform = pose;
    }

    /// <summary>Straight at the cursor, seen from the cat's face; in 1/30 degrees away from the resting look.</summary>
    protected override Point Toward(Point cursor)
    {
        const double near = 230; // how far in front of the picture the cursor is thought to be
        double size = Math.Max(ActualWidth/PictureWidth, ActualHeight/PictureHeight);
        double x = (cursor.X-ActualWidth/2)/size+PictureWidth/2-Face.X, y = (cursor.Y-ActualHeight/2)/size+PictureHeight/2-Face.Y;
        double turn = Math.Clamp(Math.Atan2(x,near)*180/Math.PI+20, -30, 72), tilt = Math.Clamp(Math.Atan2(y,Math.Sqrt(near*near+x*x))*180/Math.PI, -22, 13);
        return new((turn-RestingYaw)/30, (tilt-RestingPitch)/30);
    }

    protected override void ApplyLook()
    {
        yaw.Angle = RestingYaw+look.X*30;
        pitch.Angle = RestingPitch+look.Y*30;
    }
}
