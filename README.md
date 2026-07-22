# XRF Analysis View

A [ManiVault Studio](https://github.com/ManiVaultStudio) **View** plugin for interactive analysis of **XRF (X-ray fluorescence) images**.

The plugin takes a `Points` dataset (a spectrum of channel intensities per pixel of a set of XRF images) and renders an interactive [D3.js](https://github.com/d3/d3) chart inside a Qt WebEngine view. From the chart you can select spectral regions and peaks; the plugin computes per-channel statistics and quantiles, fits Gaussian mixtures to split peaks, and manages a tree of **subsets**. Subsets are published back to ManiVault as `Points` selections and `Clusters`, so they link with any other view opened on the same image.

## Features

- Interactive channel chart (D3.js) embedded via Qt WebEngine, bridged to C++ with `QWebChannel`.
- Per-channel statistics and quantiles over the loaded image.
- Gaussian Mixture Model (GMM) fitting to split peaks / spectral regions.
- Hierarchical subset management, published as ManiVault selections and `Clusters` for linked-view interaction.

## Requirements

- [ManiVault Studio](https://github.com/ManiVaultStudio/core) — built and installed (Core, PointData, and ClusterData components).
- Qt 6 with the **Widgets**, **WebEngineWidgets**, and **Concurrent** modules.
- A C++20 compiler and CMake ≥ 3.22.
- OpenMP (optional) — used to parallelize statistics/GMM computation when available.

The plugin config (Debug/Release) must match the ManiVault core installation you build against.

## Building

Configure from the plugin source directory, pointing `ManiVault_DIR` at your ManiVault CMake package and `CMAKE_PREFIX_PATH` at your Qt install:

```bash
# macOS (Xcode generator, multi-config)
cmake -S . -B ../build -G Xcode \
  -DCMAKE_PREFIX_PATH="~/Qt/6.9.3/macos" \
  -DManiVault_DIR="~/Development/ManiVault/install/cmake/mv"
cmake --build ../build --config Release --parallel
```

```bash
# Linux (single-config; set the build type at configure time)
cmake -S . -B ../build -G "Unix Makefiles" \
  -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_PREFIX_PATH="/path/to/Qt/6.9.3/gcc_64" \
  -DManiVault_DIR="/path/to/ManiVault/install/cmake/mv"
cmake --build ../build --parallel
```

On Windows, generate a Visual Studio solution (MSVC) with the same `-DCMAKE_PREFIX_PATH` / `-DManiVault_DIR` options and build with `--config Release`.

A post-build step automatically installs the compiled plugin into the `Plugins/` folder of your ManiVault installation, so it is picked up the next time you launch ManiVault Studio.

## Usage

1. Launch ManiVault Studio.
2. Load or import a `Points` dataset containing a set of XRF images.
3. Open the **XRF Analysis View** and drag the dataset into it.
4. Select spectral regions/peaks in the chart to compute statistics, split peaks (GMM), and create subsets. Subsets are linked to other views opened on the same image.

## Project structure

- `src/XRFAnalysisPlugin.{h,cpp}` — the `ViewPlugin` subclass and its factory.
- `src/ChartWidget.{h,cpp}` — the WebEngine widget hosting the D3 page and the `QWebChannel` bridge.
- `src/StatisticsAction`, `src/EditSubsetAction`, `src/EditSubsetsAction`, `src/FunctionWidgetAction` — settings/UI actions.
- `src/Subset.{h,cpp}`, `src/SubsetModel.{h,cpp}` — the subset tree model.
- `src/GMM.{h,cpp}` — Gaussian mixture model for peak splitting.
- `res/xrf_chart/` and `res/xrf_js_libs/` — the web front end (HTML/JS + D3), bundled into the binary via `res/xrf_chart.qrc`.

## Acknowledgements

Based on the [ExampleViewJS](https://github.com/ManiVaultStudio/ExamplePlugins) plugin, which demonstrates using a JavaScript visualization library with ManiVault.
