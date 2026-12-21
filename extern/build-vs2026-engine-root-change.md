# 改动报告：CesiumNative 编译脚本引擎路径

## 拟议改动

无。

## 已完成改动

文件：`extern/build-vs2026.bat`，默认 `UE_ROOT` 与 `EZVCPKG_BASEDIR` 设置（第 8、10 行）。

```bat
REM #region das
if not defined UE_ROOT set "UE_ROOT=C:\soft\UE532LocalBuilds_20260226\Engine\Windows"
REM #endregion
if not defined EZVCPKG_BASEDIR set "EZVCPKG_BASEDIR=D:/.ezvcpkg-vcpkg"
```

引擎路径下存在 `Engine\Build\Build.version`；vcpkg 路径使用本机已初始化的依赖缓存。
