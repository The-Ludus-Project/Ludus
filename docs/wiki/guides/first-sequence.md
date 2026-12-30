---
description: Frame two shots in your own World, cut between them in Sequencer, then change the cut and compare.
---

# Make a two-shot sequence

Put two views of your World next to each other and play them as one short clip.
You need a saved World and the native editor. No imported animation, capture
setup or code is required. The
[Sequencer page](../../architecture/sequencer-cinematics.md#author-a-sequence-in-the-world-viewport)
holds the full editing reference.

## 1. Frame the first shot

1. Open a World and save it. **Sequencer** appears in the row above the viewport.
2. Select **Sequencer**, then **New Sequence**. A new clip lasts two seconds.
3. Navigate the viewport to a wide view that shows where things are.
4. Choose **Edit → Add Camera from View** in the Sequencer. `Camera 1` now covers
   the whole clip.

## 2. Cut to the second shot

1. Type `1 s` in **Time** to move the playhead to the middle of the clip.
2. Navigate to a closer view of one thing in the scene.
3. Choose **Edit → Add Camera from View** again. This adds `Camera 2` and selects
   its row, but does not show it yet.
4. Choose **Edit → Cut to Camera**. `Camera 2` takes over from one second.

## 3. Watch the cut

Set **View** to **Sequence camera** and select **Play**. The clip loops between
the two shots. With **View** on **Editor camera**, the viewport keeps your own
view and does not show the cut.

## 4. Change one thing and compare

- **Move the cut.** Under **Camera Cuts**, select `Camera 2`, type `0.5 s` in
  **Key time** and press Return. The close view now arrives sooner and stays longer.
- **Reframe the second shot.** Move the playhead into it, select the `Camera 2`
  row and set **View** to **Pilot camera**. Navigate to a new view, then choose
  **Edit → Set Camera Key**. Return to **Sequence camera** to watch the result.

Play the clip after each change and ask what the second shot now says about the
first. **Undo** in the Sequencer restores the previous version. None of these
edits change the World.

**Save** writes the clip beside its World and lists it under **Sequences** in
Project Explorer.

## Next steps

- [Animate an object or a camera move](../../architecture/sequencer-cinematics.md#author-a-sequence-in-the-world-viewport)
  within a shot.
- [Check what image capture supports](../../architecture/sequencer-cinematics.md#run-a-sequence-capture).
  To show someone a draft now, play the clip and use your system's screen recorder.

This exercise was prompted by Zia Anger's argument that people should learn to
read and make moving images, including what two adjacent shots mean together.
Thanks to Anger and interviewer Brandon Stosuy:
[*Zia Anger on why moving images are more important than words*](https://thecreativeindependent.com/people/zia-anger-on-why-moving-images-are-more-important-than-words/),
The Creative Independent, October 19, 2016.
