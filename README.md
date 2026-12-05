## Terrario - A Terraria rewrite for the FX-9860GII / FX-9750GIII / Graph 35+E / Graph 35+E II
Check the releases tab for the latest working build of the game.\
Thanks to Lephenixnoir for their work on gint and the fxSDK.
  
### Build with Fx Studio on Windows

1. Launch Fx Studio 0.2.0 and open the repository's root `CMakeLists.txt`.
2. Use the bundled native SDK and select **Release**. Press **Ctrl+Shift+B** to build Terrario. For source-level debugging in the emulator, select **Debug** and press **F5**.
3. Export the G1A from the File menu, or copy `.fxstudio/build/Release/artifacts/addin.g1a` to the calculator.

Fx Studio bundles the SuperH toolchain, gint 2.11, OpenLibm and fxconv. The project converts the PNG sprites and proportional font during the build.

### Licenses
The source code in this repository is under the MIT license.\
The image assets in this repository are under the CC BY 4.0 license.\
See LICENSE.txt for more details.
