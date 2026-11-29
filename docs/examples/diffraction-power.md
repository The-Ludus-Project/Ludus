# Measure diffraction power

Use the native Ludus Editor to check how much light passes through a mask. You
can also compare where the light lands against a known pattern.

## Try the practice captures

Open **Reference…** from a World viewport, choose **Diffraction power**, and
select **Tutorial and practice…**. The guide on the left is bundled with the
Editor. The measurement form on the right has its own inputs. It works offline
with synthetic captures, so you can practice before preparing a scene of your own.

1. Select **Measure diffraction power** with the two prefilled captures. The
   unmasked capture sets the baseline. The masked capture has half as much light
   in total, so **Measured 50%** matches the 50% prediction.
2. Change **Predicted power through mask** to **60%** and measure again. The
   measured value is still 50%. With **Allowed difference** set to 1%, the
   measurement is outside tolerance. Set the prediction back to 50%.
3. Choose **Use practice reference pattern** and measure again. The totals agree,
   but the heatmap is orange on the left and blue on the right. The masked
   capture has more light than expected on the left and less on the right. A
   matching total can hide a difference in where the light lands.

## Measure your own captures

Return to **Diffraction power** outside the practice window. Use **Capture
images** to save two completed `.luhdr` or `.lurgcap` captures of the radiance
output from your render graph. Keep the light source, camera, resolution, and
flat matte receiving surface fixed. Remove only the mask for the baseline
render. The receiving surface must fill both frames and lie in the world XY
plane.

- Load the captures into **Render with mask** and **Render without mask**.
- Enter the receiving surface’s **Receiver position (world Z)** in metres and
  choose a **Light colour (RGB)** channel that has light in the baseline.
- Under **How to predict power**, use **Enter a percentage** if you have an
  independent prediction. Choose a Gaussian model if your setup uses a centred
  Gaussian beam and the corresponding thin absorbing mask.
- Set **Allowed difference** for your check. With an entered prediction of 50%
  and a 1% allowance, measurements from 49% to 51% of unmasked power pass.
- To see a heatmap, add a matching **Reference pattern** from an independent
  diffraction render of the masked scene.
