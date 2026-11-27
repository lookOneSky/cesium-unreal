// Copyright 2020-2024 CesiumGS, Inc. and Contributors

using UnrealBuildTool;
using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Reflection;

public class CesiumRuntime : ModuleRules
{
    public CesiumRuntime(ReadOnlyTargetRules Target) : base(Target)
    {
        PublicIncludePaths.AddRange(
            new string[] {
#region das
                Path.Combine(ModuleDirectory, Target.Platform.ToString() == "Wasm" ? "../ThirdParty/Wasm/include" : "../ThirdParty/include")
#endregion
            }
        );

        PrivateIncludePaths.AddRange(
            new string[] {
              Path.Combine(GetModuleDirectory("Renderer"), "Private")
            }
        );

#region das
#if UE_5_8_OR_LATER
        PrivateIncludePaths.Add(Path.Combine(GetModuleDirectory("Renderer"), "Internal"));
        PrivateDependencyModuleNames.Add("ChaosCore");
#endif
#endregion

        string platform;
        string libSearchPattern;
        if (Target.Platform == UnrealTargetPlatform.Win64)
        {
            platform = "Windows-AMD64-";
            libSearchPattern = "*.lib";
        }
        else if (Target.Platform == UnrealTargetPlatform.Mac)
        {
            platform = "Darwin-universal-";
            libSearchPattern = "lib*.a";
        }
        else if (Target.Platform == UnrealTargetPlatform.Android)
        {
            platform = "Android-aarch64-";
            libSearchPattern = "lib*.a";
        }
        else if (Target.Platform == UnrealTargetPlatform.Linux)
        {
            platform = "Linux-x86_64-";
            libSearchPattern = "lib*.a";
        }
        else if(Target.Platform == UnrealTargetPlatform.IOS)
        {
            platform = "iOS-ARM64-";
            libSearchPattern = "lib*.a";
        }
#region das
        else if (Target.Platform.ToString() == "Wasm")
        {
            platform = "Emscripten-" + Target.Architecture + "-";
            libSearchPattern = "lib*.a";
            PublicSystemLibraries.Add("-sDISABLE_EXCEPTION_CATCHING=0");
            PublicSystemLibraries.Add("-sFETCH=1");
            PublicSystemLibraries.Add("-sFETCH_SUPPORT_INDEXEDDB=0");
            PrivateDefinitions.Add("HAS_FUTIME=0");
            PrivateDefinitions.Add("UTIME_NEEDS_CLOSED_FILE=1");
        }
#endregion
        else
        {
            throw new InvalidOperationException("Cesium for Unreal does not support this platform.");
        }

        string libPathBase = Path.Combine(ModuleDirectory, "../ThirdParty/lib/" + platform);
        string libPathDebug = libPathBase + "Debug";
        string libPathRelease = libPathBase + "Release";

        bool useDebug = false;
        if (Target.Configuration == UnrealTargetConfiguration.Debug || Target.Configuration == UnrealTargetConfiguration.DebugGame)
        {
            if (Directory.Exists(libPathDebug))
            {
                useDebug = true;
            }
        }

    	//add jiangs
    	useDebug = false;
		string libPath = useDebug ? libPathDebug : libPathRelease;

        //libcrypto、libssl剔除
        string[] allLibs = Directory.Exists(libPath)
            ? Directory.GetFiles(libPath, libSearchPattern)
                .Where(libraryPath =>
                {
                    string libraryName = Path.GetFileNameWithoutExtension(libraryPath);
#region das
                    return Target.Platform.ToString() == "Wasm" ||
                           !libraryName.Equals("libcrypto", StringComparison.OrdinalIgnoreCase) &&
                           !libraryName.Equals("libssl", StringComparison.OrdinalIgnoreCase);
#endregion
                })
                .ToArray()
            : new string[0];

#region das
        if (Target.Platform.ToString() == "Wasm" && allLibs.Length == 0)
        {
            throw new BuildException("Cesium Wasm libraries are missing: " + libPath);
        }
#endregion
        PublicAdditionalLibraries.AddRange(allLibs);

        PublicDependencyModuleNames.AddRange(
            new string[]
            {
                "Core",
                "RHI",
                "CoreUObject",
                "Engine",
                "MeshDescription",
                "StaticMeshDescription",
                "HTTP",
                "LevelSequence",
                "Projects",
                "RenderCore",
                "SunPosition",
                "DeveloperSettings",
                "UMG",
#region das
                "Renderer"
#endregion
            }
        );

#region das
        if (Target.Platform.ToString() != "Wasm")
        {
            PublicDependencyModuleNames.Add("OpenSSL");
        }
#endregion
        // Use UE's MikkTSpace on most platforms, except Android and iOS.
        // On those platforms, UE's isn't available, so we use our own.
#region das
        if (Target.Platform != UnrealTargetPlatform.Android && Target.Platform != UnrealTargetPlatform.IOS && Target.Platform.ToString() != "Wasm")
#endregion
        {
            PrivateDependencyModuleNames.Add("MikkTSpace");
        }
        else
        {
#region das
            PrivateIncludePaths.Add(Path.Combine(ModuleDirectory, Target.Platform.ToString() == "Wasm" ? "../ThirdParty/Wasm/include/mikktspace" : "../ThirdParty/include/mikktspace"));
#endregion
        }

        PublicDefinitions.AddRange(
            new string[]
            {
                "SPDLOG_COMPILED_LIB",
                "LIBASYNC_STATIC",
                "GLM_FORCE_XYZW_ONLY",
                "GLM_FORCE_EXPLICIT_CTOR",
                "GLM_ENABLE_EXPERIMENTAL",
                "TIDY_STATIC",
                "URI_STATIC_BUILD",
                "SWL_VARIANT_NO_CONSTEXPR_EMPLACE",
				        //add jiangs
				        "SUPPORT_OLD_VERSION",
                //"SHOW_3DTILES_LOAD_TIME"//输出瓦块的各阶段时间
                // Define to record the state of every tile, every frame, to a SQLite database.
                // The database will be found in [Project Dir]/Saved/CesiumDebugTileStateDatabase.
                // "CESIUM_DEBUG_TILE_STATES",
            }
        );

        PrivateDependencyModuleNames.AddRange(new string[] {
          "Chaos",
		      //add jiangs
          "DeveloperSettings",
          "Json",
          "JsonUtilities"
        });

        if (Target.bBuildEditor == true)
        {
            PublicDependencyModuleNames.AddRange(
                new string[] {
                    "UnrealEd",
                    "Slate",
                    "SlateCore",
                    "WorldBrowser",
                    "ContentBrowser",
                    "MaterialEditor"
                }
            );
        }

        DynamicallyLoadedModuleNames.AddRange(
            new string[]
            {
                // ... add any modules that your module loads dynamically here ...
            }
        );

#region das
#if UE_5_7_OR_LATER
        CppCompileWarningSettings.ShadowVariableWarningLevel = WarningLevel.Off;
#else
        ShadowVariableWarningLevel = WarningLevel.Off;
#endif
#endregion
        IncludeOrderVersion = EngineIncludeOrderVersion.Unreal5_2;
        PCHUsage = PCHUsageMode.UseExplicitOrSharedPCHs;

        CppStandard = CppStandardVersion.Cpp20;
        bEnableExceptions = true;
    }
}
