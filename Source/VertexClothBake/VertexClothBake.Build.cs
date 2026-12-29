// VertexClothBake - offline vertex cloth simulation baked back to garment bones. Editor only, depends on no other project plugin.
using UnrealBuildTool;

public class VertexClothBake : ModuleRules
{
    public VertexClothBake(ReadOnlyTargetRules Target) : base(Target)
    {
        PCHUsage = PCHUsageMode.UseExplicitOrSharedPCHs;
        PublicDependencyModuleNames.AddRange(new[] { "Core", "CoreUObject", "Engine", "DeveloperSettings" });
        PrivateDependencyModuleNames.AddRange(new[] { "UnrealEd", "Slate", "SlateCore", "Json", "Projects", "AssetTools", "AssetRegistry", "ContentBrowser", "PropertyEditor", "InputCore", "EditorStyle", "ProceduralMeshComponent" });
    }
}
