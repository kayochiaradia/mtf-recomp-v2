# Court coverage and rendering

2026-12-18, base `05d5282` plus local changes, Windows 11 Pro, Core i9-11900K, 64 GB, RTX 5080,
NVIDIA 621.47, Vulkan 1.4.357. The local 1.1.1 installation used the static shader pack.
The tests used isolated saves, the Vulkan renderer at 2560 × 1440 and null audio. Only the
local ignored build folder holds pictures, streams and individual logs. Other hardware,
operating systems and physical display paths were not tested in this run.

## What to check

For each selector position, verify the selected surface in the menu and in an actual match.
Inspect court boundaries, ground, players, ball, net, lighting and interface in the applicable
phase. Use the validation layer and check draws, dispatches, missing shaders and failed pipelines.
With DLAA requested, check actual evaluations. A ready provider alone is insufficient.

For the [line and occlusion checks](../dev/reference/vk-backend.md#court-lines) replay identical
streams. Compare both contrast over time and mean contrast. Merely dimming the line could
otherwise look like less variation. All coordinates below are physical pixels from top left.

## Far court in Academy doubles

An unfiltered moving-camera replay reproduced the fault with temporal reconstruction off.
The two cameras face different court constructions. The clay match looks at white stripes
between patches of grass. The grass match looks at white paint over a continuous blue surface.
Use the same local command stream for each comparison, native scene scale, high shadows and
texture filtering. This table changes only the listed features. The earlier executable has the
same lighting-chain fix and predates the changes to GTAO and line sampling.

| Method | Clay match, mean contrast | Relative deviation | Grass match, mean contrast | Relative deviation | Blue line almost invisible |
|---|---:|---:|---:|---:|---:|
| Before, no AA, GTAO off | 129.50 | 21.24% | 53.33 | 58.21% | 19/69 |
| Before, no AA, GTAO on | 113.07 | 24.97% | 53.41 | 57.91% | 19/69 |
| After, no AA, GTAO off | 144.55 | 3.94% | 55.94 | 6.94% | 0/69 |
| After, no AA, GTAO on | 144.55 | 3.94% | 55.94 | 6.94% | 0/69 |
| After, original AA, GTAO on | 144.56 | 3.92% | 54.99 | 7.50% | 0/69 |
| Before, DLAA, GTAO on | 138.91 | 15.75% | 56.00 | 7.01% | 0/69 |
| After, DLAA, GTAO on | 151.98 | 1.44% | 60.13 | 2.15% | 0/69 |
| After, FSR Native AA, GTAO on | 145.59 | 3.84% | 69.98 | 8.09% | 0/69 |

Relative deviation is the population standard deviation of integrated contrast divided by its
mean. It includes motion and changes in illumination. It is not a direct measure of perceived
flicker. Each method uses the same tracking window for its camera.

- Clay match, frames 1500–1599. Average encoded RGB across columns 1295–1344. Find the
  brightest row from 238 through 252. Sum the seven rows around that peak, subtracting a
  linear background estimate between the median of rows 4–6 above and below. Peak-to-peak
  changes between successive frames reached 78.25 before and 14.75 after with GTAO and no AA.
- Grass match, frames 1856–1924. Take the median pixel intensity across columns 1324–1369.
  Search rows 229–252 for the strongest contrast against neighbours three rows either side.
  Start at row 242 in the first three frames to exclude a second line entering the top of the
  box. A peak below 15 out of 255 is counted as almost invisible. Use the sum of the three
  rows about the peak above that background for the integrated contrast. Constant-weight
  paint can lower the peak of a thick stripe. Its mean moving-line contrast here changed
  by about 5% with GTAO on and no AA.

Before restricting coverage by the model matrix, a separate check without AF, high shadows,
GTAO or AA gave deviations of 3.70% and 7.18%. Forcing ordinary descriptor sets in that
diagnostic build under Vulkan validation gave
identical pixels to push descriptors at clay frames 1412 and 1518–1520 and grass frames 1856,
1892 and 1930. No validation messages, missing shaders, pipeline failures or skipped draws.

## Foreground control

The player's turf uses the same geometry and programs as the neighbouring turf. Compare the
two settings of `--court-lines` with the c6 check, GTAO on, AA off and `--vk-trace 1892`
in the grass match. The albedo image changed at 3,563 pixels, all in rows 184–260. Its alpha
and both depth dumps were identical. The storage used for normals was also used for the
tone-mapped output by the end of the frame, so its final dump cannot verify original normals.
The finished frame differed at 2,852 pixels below row 419, at most 2 out of 255 per channel.
For each of grass frames 1856, 1877, 1892, 1902 and 1930 and clay frames 1412, 1518–1520 and 1575
the mean absolute difference there, taking the largest channel per pixel, was under 0.002
levels. The largest channel difference over those frames was 3. Check albedo before drawing
conclusions about foreground filtering from the final image alone.

## Ambient occlusion

The front of the grass court showed a moving band. For the same 69 grass frames, subtract
the mean encoded RGB with GTAO on from the matching picture with it off. In columns 265–2294
use green pixels from the unshaded picture (G > 72, G > R + 23 and G > B + 40). Average this
attenuation by row. Between rows 800 and 969, find the largest drop from the previous 20 rows
to the next 20. Its median fell from 2.38 to 0.53 encoded levels with AA off. Before the fix
the strongest drop tracked rows 906–915. The mean absolute adjacent-row difference in the
shadow signal at rows 700–899 went from 1.77 to 0.73. The change redistributes shading.
In the closer grass at rows 1150–1229 the mean attenuation rose from 5.81 to 7.23.

A separate Vulkan compute test on the same GPU passed the compiled host shaders over a
384 × 1440 synthetic depth image. The receding plane added 122 units of reciprocal distance
per row near a value of 30000, in units of 2⁻²⁴. Raising two rows by 131 made the old tangent
reverse. Maximum red attenuation on the stripe fell from 18 to 0. The contact shadow at a
separate depth step stayed visible (17 to 18). A constant-depth tile reaching the top and
bottom edges lost up to 15 red levels before and zero after. Sky and alpha were unchanged.
Both embedded compute programs passed `spirv-val --target-env vulkan1.3`.
