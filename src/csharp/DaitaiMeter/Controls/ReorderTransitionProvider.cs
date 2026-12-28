using System.Numerics;
using Microsoft.UI.Composition;
using Microsoft.UI.Xaml.Controls;
using Microsoft.UI.Xaml.Hosting;
using Windows.Foundation;

namespace DaitaiMeter.Controls;

/// <summary>
/// 行の追加・削除・入れ替えをなめらかに見せる。
/// </summary>
/// <remarks>
/// WinUI の <c>DefaultElementAnimator</c> の実装をそのまま持ってきている。
/// DPS の順位が入れ替わったとき、行が「ぬるっ」と移動するのはこの Move の処理による。
/// </remarks>
internal sealed class ReorderTransitionProvider : ItemCollectionTransitionProvider
{
    private const double AnimationDurationInMs = 300.0;
    private const float AnimationSlowdownFactor = 1.0f;

    /// <inheritdoc />
    protected override bool ShouldAnimateCore(ItemCollectionTransition transition) => true;

    /// <inheritdoc />
    protected override void StartTransitions(IList<ItemCollectionTransition> transitions)
    {
        var addTransitions = new List<ItemCollectionTransition>();
        var removeTransitions = new List<ItemCollectionTransition>();
        var moveTransitions = new List<ItemCollectionTransition>();

        foreach (var transition in transitions)
        {
            switch (transition.Operation)
            {
                case ItemCollectionTransitionOperation.Add:
                    addTransitions.Add(transition);
                    break;
                case ItemCollectionTransitionOperation.Remove:
                    removeTransitions.Add(transition);
                    break;
                case ItemCollectionTransitionOperation.Move:
                    moveTransitions.Add(transition);
                    break;
            }
        }

        StartAddTransitions(addTransitions, removeTransitions.Count > 0, moveTransitions.Count > 0);
        StartRemoveTransitions(removeTransitions);
        StartMoveTransitions(moveTransitions, removeTransitions.Count > 0);
    }

    private static void StartAddTransitions(
        IList<ItemCollectionTransition> transitions,
        bool hasRemoveAnimations,
        bool hasMoveAnimations)
    {
        foreach (var transition in transitions)
        {
            var progress = transition.Start();
            var visual = ElementCompositionPreview.GetElementVisual(progress.Element);
            var compositor = visual.Compositor;

            var fadeIn = compositor.CreateScalarKeyFrameAnimation();
            fadeIn.InsertKeyFrame(0.0f, 0.0f);
            if (hasMoveAnimations && hasRemoveAnimations)
            {
                fadeIn.InsertKeyFrame(0.66f, 0.0f);
            }
            else if (hasMoveAnimations || hasRemoveAnimations)
            {
                fadeIn.InsertKeyFrame(0.5f, 0.0f);
            }

            fadeIn.InsertKeyFrame(1.0f, 1.0f);
            fadeIn.Duration = TimeSpan.FromMilliseconds(
                AnimationDurationInMs *
                ((hasRemoveAnimations ? 1 : 0) + (hasMoveAnimations ? 1 : 0) + 1) *
                AnimationSlowdownFactor);

            var batch = compositor.CreateScopedBatch(CompositionBatchTypes.Animation);
            visual.StartAnimation("Opacity", fadeIn);
            batch.End();
            batch.Completed += (_, _) => progress.Complete();
        }
    }

    private static void StartRemoveTransitions(IList<ItemCollectionTransition> transitions)
    {
        foreach (var transition in transitions)
        {
            var progress = transition.Start();
            var visual = ElementCompositionPreview.GetElementVisual(progress.Element);
            var compositor = visual.Compositor;

            var fadeOut = compositor.CreateScalarKeyFrameAnimation();
            fadeOut.InsertExpressionKeyFrame(0.0f, "this.CurrentValue");
            fadeOut.InsertKeyFrame(1.0f, 0.0f);
            fadeOut.Duration = TimeSpan.FromMilliseconds(AnimationDurationInMs * AnimationSlowdownFactor);

            var batch = compositor.CreateScopedBatch(CompositionBatchTypes.Animation);
            visual.StartAnimation("Opacity", fadeOut);
            batch.End();
            batch.Completed += (_, _) =>
            {
                visual.Opacity = 1.0f;
                progress.Complete();
            };
        }
    }

    private static void StartMoveTransitions(
        IList<ItemCollectionTransition> transitions,
        bool hasRemoveAnimations)
    {
        foreach (var transition in transitions)
        {
            var progress = transition.Start();
            var visual = ElementCompositionPreview.GetElementVisual(progress.Element);
            var compositor = visual.Compositor;

            var batch = compositor.CreateScopedBatch(CompositionBatchTypes.Animation);
            if (transition.OldBounds.X != transition.NewBounds.X ||
                transition.OldBounds.Y != transition.NewBounds.Y)
            {
                AnimateOffset(visual, compositor, transition.OldBounds, transition.NewBounds, hasRemoveAnimations);
            }

            batch.End();
            batch.Completed += (_, _) => progress.Complete();
        }
    }

    private static void AnimateOffset(
        Visual visual,
        Compositor compositor,
        Rect oldBounds,
        Rect newBounds,
        bool hasRemoveAnimations)
    {
        var offsetAnimation = compositor.CreateVector2KeyFrameAnimation();

        offsetAnimation.SetVector2Parameter("delta", new Vector2(
            (float)(oldBounds.X - newBounds.X),
            (float)(oldBounds.Y - newBounds.Y)));
        offsetAnimation.SetVector2Parameter("final", new Vector2());
        offsetAnimation.InsertExpressionKeyFrame(0.0f, "this.CurrentValue + delta");
        if (hasRemoveAnimations)
        {
            offsetAnimation.InsertExpressionKeyFrame(0.5f, "delta");
        }

        offsetAnimation.InsertExpressionKeyFrame(1.0f, "final");
        offsetAnimation.Duration = TimeSpan.FromMilliseconds(
            AnimationDurationInMs * ((hasRemoveAnimations ? 1 : 0) + 1) * AnimationSlowdownFactor);

        visual.StartAnimation("TransformMatrix._41_42", offsetAnimation);
    }
}
