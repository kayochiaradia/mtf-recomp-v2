// DLSS 5: NVIDIA's neural rendering model over the upscaler's picture, before tone mapping and the HUD. Optional: the
// player's own nvngx_dlssnr.dll, an NVIDIA GPU and an upscaler that drew the frame; else the picture stays as it was.
// doc: docs/dev/reference/neural-rendering.md
#pragma once
#include "vk_exec.h"
#include "vk_ngx.h"

// The folder of the player's model for NGX's search list; NULL without the file.
const wchar_t *vk_neural_folder(void);
void vk_neural_probe(const NgxParams *caps);   // the NGX probe's thread, once super sampling answered
void vk_neural_settings(void);                 // the dlss5 rows, applied at once
int vk_neural_available(void);                 // the model can run here (any thread)
float vk_neural_ms(void);                      // one view's GPU time, passes included; < 0: not drawn, not measured (any thread)
int vk_neural_drawn(void);                     // the last scene went through it (any thread)
// The replay thread, after the upscaler wrote view->output: the picture to show instead, NULL: that output.
const ViewSurface *vk_neural_draw(VkRec *r, const ViewInput *view);
// The NGX side (vk_neural_ngx.c): feature 18 made with these settings (percents; style is DLSSNR.Style), and one run.
typedef struct {
    VkExtent2D size;
    int style, intensity, structure, tone, skin, mask;
} NeuralMake;
enum { NEURAL_COLOR, NEURAL_DEPTH, NEURAL_MOTION, NEURAL_OUTPUT, NEURAL_IMAGES };
VkExtent2D vk_neural_size(VkExtent2D display, int percent);   // rounded up to the model's multiple of 8
NgxResult vk_neural_ngx_make(const NgxApi *api, VkCommandBuffer cb, const NeuralMake *make, NgxParams **params,
                             NgxHandle **feature);
NgxResult vk_neural_ngx_run(const NgxApi *api, VkCommandBuffer cb, NgxParams *params, const NgxHandle *feature,
                            NgxImage images[NEURAL_IMAGES], int reset);
void vk_neural_release(unsigned index);        // the model of a split-screen view that is no longer drawn
void vk_neural_stop(void);                     // the GPU is idle and NGX still open
