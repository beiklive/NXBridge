# 构建与测试

在装有 devkitPro 的 shell 中运行。需要 devkitA64、libnx、switch-tools、GNU Make 和 Switch portlibs。Makefile 链接 FreeType、HarfBuzz、bzip2、libpng、libjpeg、libcurl、libsodium、zlib。检查 `DEVKITPRO` 指向工具链根目录，项目路径尽量避免空格。

```sh
python -m pip install -r requirements.txt
make -B -j4 all
python -B -m unittest discover -s tests
```

输出包括 `build/NXBridge.nro`、内嵌的 `build/exefs.nsp`、`build/libnxbridge.a`、`build/crash.o` 和两个示例。SDK 单独下载包只支持重新链接示例，完整设备构建使用源码仓库。

## 开发者自行签名

预编译版可用配对、截图、操作、后台、日志和工作区。签名测试 NRO 需要设备信任的密钥。请在独立源码副本中按以下步骤创建自己的身份。已有配对时跳过第一步。

```sh
python -B -m host.pair
python -B tools/developer_key.py
make -B -j4 all
python -B tools/sign_release.py
```

生成的 `private/developer.hpp` 只含开发公钥，编译时优先使用。`private/update.key` 是私钥，只保存在可信开发机。首次切换签名身份需手动安装重新编译的 NRO，不能用新密钥给只信任旧密钥的设备在线更新。开发机和正式构建应使用不同目录，切换后完整重建。预编译 SDK 库不包含所需的签名私钥。

按安装说明完成配对，确认处于支持 NextLoad 的 NXBridge 前台，再运行 `python -B -m host.lan test build/smoke.nro --restart --cleanup -o reports/run01`。检查报告、截图和程序返回结果。应用开发接口见 [SDK 指南](lab.md)。

## 打包

从完整源码根目录执行。默认公开包不包含配对凭据。`--paired` 仅供私人使用。

```sh
python -B tools/package.py --output .
python -B tools/package_sdk.py --output .
python -B tools/package_portable.py --release-dir release/switch/NXBridge
```

发布时不要上传整个输出目录。仅选择核验过的未配对包、配套更新文件和校验清单。更新版本号前记录已发布模块的 SHA-256，将它加入 `device/background.cpp` 的 priorModule 列表，防止覆盖未知模块。

## 可选的本机测试

Windows 的 MSYS2 MINGW64 可执行 `make preview`。它需要原生 g++、FreeType、PNG、JPEG、curl、sodium，以及 Windows 的 Segoe UI 和微软雅黑。运行 `./build/preview.exe` 在 docs/screens 生成使用示例数据的界面预览。其余平台可直接运行 Python 测试，部分依赖原生测试程序的用例会跳过。

```sh
for t in workspace wolog; do
  g++ -std=c++17 -Wall -Wextra -Werror -Idevice tests/$t.cpp device/$t.cpp -lsodium -o build/${t}_test.exe
done
python -B -m unittest discover -s tests
```
