using System.Windows;
using System.Windows.Controls.Primitives;

namespace FallDetectionSystem.View.Controls;

/// <summary>A UniformGrid that picks its column count from the available width.</summary>
public class AdaptiveUniformGrid : UniformGrid
{
    public static readonly DependencyProperty MinItemWidthProperty = DependencyProperty.Register(
        nameof(MinItemWidth), typeof(double), typeof(AdaptiveUniformGrid),
        new FrameworkPropertyMetadata(180.0, FrameworkPropertyMetadataOptions.AffectsMeasure));

    public static readonly DependencyProperty MaxColumnsProperty = DependencyProperty.Register(
        nameof(MaxColumns), typeof(int), typeof(AdaptiveUniformGrid),
        new FrameworkPropertyMetadata(12, FrameworkPropertyMetadataOptions.AffectsMeasure));

    public double MinItemWidth
    {
        get => (double)GetValue(MinItemWidthProperty);
        set => SetValue(MinItemWidthProperty, value);
    }

    public int MaxColumns
    {
        get => (int)GetValue(MaxColumnsProperty);
        set => SetValue(MaxColumnsProperty, value);
    }

    protected override Size MeasureOverride(Size constraint)
    {
        if (!double.IsInfinity(constraint.Width) && MinItemWidth > 0)
        {
            var columns = Math.Clamp((int)(constraint.Width / MinItemWidth), 1, Math.Max(1, MaxColumns));
            var visibleChildren = InternalChildren.Cast<UIElement>().Count(c => c.Visibility != Visibility.Collapsed);
            if (visibleChildren > 0)
            {
                columns = Math.Min(columns, visibleChildren);
            }

            if (Columns != columns)
            {
                Columns = columns;
            }
        }

        return base.MeasureOverride(constraint);
    }
}
