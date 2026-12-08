using UnrealBuildTool;

[SupportedPlatforms("Win64")]
public class QuickBuildTraceTarget : TargetRules
{
    public QuickBuildTraceTarget(TargetInfo Target) : base(Target)
    {
        Type = TargetType.Program;
        LaunchModuleName = "QuickBuildTrace";
        LinkType = TargetLinkType.Monolithic;
        DefaultBuildSettings = BuildSettingsVersion.Latest;
        IncludeOrderVersion = EngineIncludeOrderVersion.Latest;
        bIsBuildingConsoleApplication = true;
        bBuildDeveloperTools = false;
        bBuildWithEditorOnlyData = false;
        bCompileAgainstEngine = false;
        bCompileAgainstCoreUObject = false;
        bCompileAgainstApplicationCore = false;
        bCompileICU = false;
    }
}
