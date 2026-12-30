RecipeJump test plugin (untested, not yet compiled)

Needs: Windows, Visual Studio 2022 or later with "Desktop development with C++",
CMake, Git and vcpkg (set the VCPKG_ROOT environment variable to its folder).
In game: KCSE and the Address Library installed.

BUILD (in "x64 Native Tools Command Prompt for VS")
  git clone https://github.com/JerryYOJ/libKCD2
  (copy this RecipeJump folder into libKCD2\Projects\)
  cd libKCD2
  cmake -S .buildenv -B .buildenv\build -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo -DCMAKE_TOOLCHAIN_FILE=%VCPKG_ROOT%\scripts\buildsystems\vcpkg.cmake
  cmake --build .buildenv\build --target RecipeJump

INSTALL
  Copy RecipeJump.dll (in .buildenv\build\RecipeJump) to
  <game folder>\KCSE\Plugins\

TEST
  1. Use an alchemy bench and open the recipe book.
  2. Turn a few pages in, press F7.
  3. Turn elsewhere, press F8. It should flip back to the start, then forward
     until it reaches your recipe.

SEND BACK
  Any build errors (the first few lines), or the [RecipeJump] lines from kcd.log
  and what you saw on screen.
