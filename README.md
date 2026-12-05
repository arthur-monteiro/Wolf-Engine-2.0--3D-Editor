# Wolf-Engine 2.0 - 3D Editor

This project is a 3D editor using the [Wolf-Engine 2.0](https://github.com/arthur-monteiro/WolfEngine-2.0).

<p align="center">
  <img src="./Screenshots/sponza_intel.png"  width="1080"/>
</p>

Currently in development.

## Installation

Build with CMake, it will automatically download the right Wolf-Engine version.

## Setup

In `Wolf Engine 2.0 - 3D Editor\config` create a file `editor.ini` with the options:
| Name | Info | Mandatory |
| ---  | --- | --- |
| dataFolder | The folder where you want to store the data | Mandatory |
| defaultScene | Local path (within the `dataFolder`) of the scene to load at startup | Optional |
| enableDebugDraw | 1 or 0 to enable / disable debug draw | Optional |
| enableRayTracing | 1 or 0 to enable / disable ray tracing | Optional |

Each line must define a new option with the syntax `optionName`=`value`

Example:
```
dataFolder=F:\Data
defaultScene=Saves\Scenes\sponza_intel.json
enableDebugDraw=1
enableRayTracing=1
```

## Features

### GPU-Driven rendering
A GPU-driven rendering pipeline that offloads culling, LOD selection, and draw submission to the GPU to reduce CPU overhead and draw call bottlenecks. Depending on engine configuration, rendering operates in one of two modes:

#### 1. Instance culling and LOD selection (Indirect Draws)
Instance visibility and Level-of-Detail (LOD) selection are evaluated directly on the GPU then surviving instances and selected LOD levels are rendered indirectly.

<p align="center">
  <img src="./Screenshots/sponza_lods.png"  width="1080"/>
</p>

#### 2. Instance culling and DAG meshlet culling
- **Instance Culling:** Initial instance-level culling filters out non-visible objects on the GPU.
- **DAG meshlet culling:** Meshlets are traversed and culled using a Directed Acyclic Graph (DAG) hierarchy. \
Meshlets are rendered using a mesh shader.

<p align="center">
  <img src="./Screenshots/sponza_meshlets.png"  width="1080"/>
</p>

#### Streaming
- **LOD streaming:** Streams LOD levels based on GPU readback.
- **Meshlet and cluster streaming:** Streams meshlet payloads and cluster metadata (groups of meshlets containing bounding spheres, screen-space error metrics, ...).

### Ray traced soft shadows 
Shadows computed using ray tracing (1 ray per pixel). Left: cascaded shadow mapping (CSM); right: ray tracing

<p align="center">
  <img src="./Screenshots/shadows/csm0.png" width="350" alt="Cascaded shadow mapping" />
  &nbsp;&nbsp;&nbsp;&nbsp;&nbsp;&nbsp;
  <img src="./Screenshots/shadows/rt0.png" width="350" alt="Ray tracing" />
</p>
<p align="center">
  <img src="./Screenshots/shadows/csm1.png" width="350" alt="Cascaded shadow mapping" />
  &nbsp;&nbsp;&nbsp;&nbsp;&nbsp;&nbsp;
  <img src="./Screenshots/shadows/rt1.png" width="350" alt="Ray tracing" />
</p>

### Memory profiling
In the editor you can see have a quick view with some statistics (1st screenshot). Clicking on "Export VRAM tracking" creates a JSON file you can open with `reports/viewer/vramTrackingViewer.html` where you can have a better view on memory allocated.
<p align="center">
  <img src="./Screenshots/memoryProfiling/quick_view.png" width="350" alt="Quick view" />
  &nbsp;&nbsp;&nbsp;&nbsp;&nbsp;&nbsp;
  <img src="./Screenshots/memoryProfiling/web_0.png" width="350" alt="Web view 0" />
</p>
<p align="center">
  <img src="./Screenshots/memoryProfiling/web_1.png" width="350" alt="Web view 1" />
  &nbsp;&nbsp;&nbsp;&nbsp;&nbsp;&nbsp;
  <img src="./Screenshots/memoryProfiling/web_2.png" width="350" alt="Web view 2" />
</p>


### [Real-time voxel-based global illumination](voxelGI_README.md) 
Realtime capture of indirect lighting and sky lighting.

<p align="center">
  <img src="./Screenshots/global_irradiance.png"  width="1080"/>
</p>

### Automated LOD optimization pipeline
Re-compute vertex color and normal for lower LODs in order to keep correct data. Before / after:
<p align="center">
  <img src="./Screenshots/vertexDataRecomputation/vertex_color_before.png" width="350" alt="Description of the image before changes" />
  &nbsp;&nbsp;&nbsp;&nbsp;&nbsp;&nbsp;
  <img src="./Screenshots/vertexDataRecomputation/vertex_color_after.png" width="350" alt="Description of the image after changes" />
</p>

<p align="center">
  <img src="./Screenshots/vertexDataRecomputation/vertex_normal_before.png" width="350" alt="Description of the image before changes" />
  &nbsp;&nbsp;&nbsp;&nbsp;&nbsp;&nbsp;
  <img src="./Screenshots/vertexDataRecomputation/vertex_normal_after.png" width="350" alt="Description of the image after changes" />
</p>

### Color grading
You can load a .cube file (rec709) to apply a "look" on the final image.

<p align="center">
  <img src="./Screenshots/color_grading.png"  width="1080"/>
</p>

### Particles

<p align="center">
  <img src="./Screenshots/particles.gif"  width="1080"/>
</p>

### Animations

<p align="center">
  <img src="./Screenshots/animations.gif"  width="1080"/>
</p>

### Dynamic texture streaming and virtual texturing
Textures are divided into mutliple slices to only load what's visible on screen.

<p align="center">
  <img src="./Screenshots/texture_slices_loading.gif"  width="1080"/>
</p>

## Scenes

### Zorah (WIP)
Loads and display the Zorah scene containing around 1.8 billion unique triangles and 2.1 billion instanced triangles.

<p align="center">
  <img src="./Screenshots/zorah/combined.png" width="1080"/>
</p>


### [Snowy sponza (WIP)](snowy_sponza_README.md)

<p align="center">
  <img src="./Screenshots/snowySponza/scene.gif" width="1080"/>
</p>
