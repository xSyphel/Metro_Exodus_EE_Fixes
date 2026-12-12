An add-on for [ReShade](https://reshade.me) that brings DLSS Ray Reconstruction, ray traced sun shadows and various fixes to Metro Exodus Enhanced Edition.

## Important note

This addon is WIP and is quite early in development towards an actually stable version. The current state is playable but far from bug free. Check the known issues section for more info. This mod will have a performance impact at it's current stage in development. 

## Features

**Rendering**
- **DLSS Ray Reconstruction:** replaces the game's denoiser with NVIDIA's, for sharper and faster reacting ray traced light and reflections.
- **DLSS models:** choose the DLSS upscaler's model, CNN or transformer and different models. (Only works when Ray Reconstruction is off)
- **Ray traced sun shadows:** rays towards the sun and moon within 180m add the shadows of small objects that the shadow maps miss.
- **Soft sun shadows (PCSS):** sun shadows are sharp where an object touches a surface and get softer further away.
Only works with ray traced sun shadows.
- **Prioritize ray traced reflections:** glossy surfaces use ray traced reflections instead of screen space ones, so reflections no longer break at the screen borders or behind objects. Screen space is kept only for things beyond 96 m.
- **Larger texture pool:** more high resolution textures loaded at once (2x, 4x or 8x), with a video memory readout to pick a size that fits your card.

**Display and Latency**
- **Borderless fullscreen:** fullscreen runs as a borderless window, for quicker alt-tabbing.
- **NVIDIA Reflex:** On or On + Boost, for lower input latency.

**Bug Fixes**
- **Bounce light fix:** bounce light on characters and bumpy surfaces no longer comes out wrong because of the simplified ray tracing geometry, and it reacts faster to changes in light.
- **Rays through flames and smoke:** flames and smoke no longer block rays or show up as bright flickering rays, in bounce light and/or reflections.
- **Soft light from small lamps:** small lamps like candles no longer cause flickering rays in the dark.
- **Glossy dot fix:** glossy surfaces no longer get bright rays. Needs ray reconstruction to be enabled.
- **Screen space reflection fix:** screen space reflections follow moving objects and fade out at the screen borders instead of turning black.
- **Reflection lighting fix:** lamps and the sun light surfaces seen in ray traced reflections correctly, and reflections in dark places no longer glow with sky light that isn't there.
- **Water reflection fix:** White noise in distant water reflections. (Seen in Volga on the left of the lighthouse tower)
- **Dust storm shadow fix:** dust storms no longer darken with the camera. (needs testing)
- **Light beam trail fix:** moving light beams no longer leave trails in fog.
- **Fog black squares fix:** no more black squares in fog. (Mostly seen in Volga when scoping)
- **Smoke blur fix:** smoke, dust and glass are blurred with the rest of the image in the menu.
- **Far shadows in scopes:** sun shadows no longer end in a visible line when aiming through a scope.
- **Shadows from behind the camera:** shadows of objects behind you no longer flicker or vanish.
- **Windshield fix:** windshields no longer smear what is behind them while driving.
- **DLSS fixes:** DLSS gets 16-bit color instead of 11-bit. Motion vectors are corrected for hands, people, heat haze and wavy glass, and added for plants in the wind. The history is reset at camera cuts.
- **Poster and dirt flicker fix:** posters, dirt and stains on walls no longer flicker.
- **Invalid pixel value fix:** rare corrupted values can no longer spread and turn the terrain or the screen black.
- **PhysX fix:** debris such as broken planks and train barricades no longer freezes in mid-air. (needs testing)

Every listed fix and feature can be turned on or off on its own. 
There's also a global on/off feature which should help if you'd like to compare how the game looks before and after the addon (minus the ones that require a restart).

## Comparisons

It's better if you get icat or similar to view them as a splitscreen for easier comparisons. 

**Scene 1**
| Off | On |
|---|---|
| ![](images/MetroExodus%202026-12-12%2001-25-45_2.jpg) | ![](images/MetroExodus%202026-12-12%2001-25-41_1.jpg) |

**Scene 2**
| Off | On |
|---|---|
| ![](images/MetroExodus%202026-12-12%2001-26-29_3.jpg) | ![](images/MetroExodus%202026-12-12%2001-26-31_4.jpg) |

**Scene 3**
| Off | On |
|---|---|
| ![](images/MetroExodus%202026-12-12%2001-26-39_5.jpg) | ![](images/MetroExodus%202026-12-12%2001-26-41_6.jpg) |

**Scene 4**
| Off | On |
|---|---|
| ![](images/MetroExodus%202026-12-12%2001-27-06_7.jpg) | ![](images/MetroExodus%202026-12-12%2001-27-08_8.jpg) |

**Scene 5**
| Off | On |
|---|---|
| ![](images/MetroExodus%202026-12-12%2001-28-43_9.jpg) | ![](images/MetroExodus%202026-12-12%2001-28-45_10.jpg) |

**Scene 6**
| Off | On |
|---|---|
| ![](images/MetroExodus%202026-12-12%2001-29-09_11.jpg) | ![](images/MetroExodus%202026-12-12%2001-29-11_12.jpg) |

**Scene 7**
| Off | On |
|---|---|
| ![](images/MetroExodus%202026-12-12%2001-31-31_13.jpg) | ![](images/MetroExodus%202026-12-12%2001-31-33_14.jpg) |

## Known Issues

- The 4x scope dark tint on the glass fails to follow camera movement on RR preset F.
- The dirt texture on 4x scope smears when camera moves.
- The heat effect that is seen in Volga map appears as a ripple on the ground when standing still with RR preset F.
- Original game bug: Some double sided meshes have flickering (seen in Volga).
- Light slightly leaks into a closed room through corners in very specific locations that have poor geometry / build.
- During sunrises (and maybe sunsets?) some interiors may have speck like reflections of light in cracks.
- Original game bug: Light tends to stay temporarily accumilated in stray spots.
- Some candles (and maybe specific light sources?) may have reduced brightness as side effect of fixing uneven ray brightness.
- The red light of a scope during the paused menu appears brighter than it should.

## Requirements

- Metro Exodus Enhanced Edition (Steam)
- ReShade 6.8 or newer with add-on support
- The game's quality preset set to **Extreme**: with other presets, the addon won't work correctly.
- For ray reconstruction: `nvngx_dlssd.dll` in the game's folder.

## Installation

1. Install ReShade with add-on support for `MetroExodus.exe`, as DirectX 12.
2. Get `nvngx_dlssd.dll` from [here](https://www.techpowerup.com/download/nvidia-dlss-3-ray-reconstruction-dll/) and put
   it into the game folder.
3. Put `renodx-metroexoduseefixes.addon64` into the game folder.
4. Start the game and press Home. The settings are in the Add-ons tab, under Metro Exodus EE Fixes.

## Building

The add-on is built as a part of [RenoDX](https://github.com/clshortfuse/renodx), with Visual Studio 2022 and CMake:

```
git clone --recursive https://github.com/clshortfuse/renodx
git clone https://github.com/xSyphel/Metro_Exodus_EE_Fixes renodx/src/games/metroexoduseefixes
cd renodx
cmake --preset vs-x64
cmake --build build.vs --config Release --target metroexoduseefixes
```

The shaders are compiled with `dxc.exe` 1.9.2602 or newer, which RenoDX expects in its `bin` folder. The add-on is
written to `build.vs/Release/renodx-metroexoduseefixes.addon64`.
