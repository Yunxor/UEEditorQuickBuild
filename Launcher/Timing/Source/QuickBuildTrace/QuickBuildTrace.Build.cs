using UnrealBuildTool;

public class QuickBuildTrace : ModuleRules
{
    public QuickBuildTrace(ReadOnlyTargetRules Target) : base(Target)
    {
        PublicIncludePathModuleNames.Add("Launch");
        PrivateDependencyModuleNames.AddRange(new[] { "Core", "Projects", "TraceAnalysis" });
    }
}
