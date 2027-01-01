# Rvstudios 0.1 (untested first build)

## Mac (AU + VST3)
Needs Xcode and CMake.

    cmake -B build -G Xcode
    cmake --build build --config Release

Copy `AU/Rvstudios.component` to `~/Library/Audio/Plug-Ins/Components`
and `VST3/Rvstudios.vst3` to `~/Library/Audio/Plug-Ins/VST3`
(both are in `build/Rvstudios_artefacts/Release`).

## iPad (AUv3 for Cubasis 3)
    cmake -B ios -G Xcode -DCMAKE_SYSTEM_NAME=iOS
Open the project in Xcode, choose your Apple signing team for both the
Standalone and AUv3 targets, run the Standalone app on the iPad once,
then add Rvstudios as an effect in Cubasis.

## GitHub
    git init && git add . && git commit -m "Rvstudios 0.1"
    git branch -M main
    git remote add origin https://github.com/YOUR_NAME/Rvstudios.git
    git push -u origin main
The Actions tab then builds the Mac plugins and compile-checks iOS.
