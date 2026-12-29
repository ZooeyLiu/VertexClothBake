// VertexClothBake - the preview controls in the panel of the asset.
#pragma once

#include "CoreMinimal.h"
#include "IDetailCustomization.h"

class FVertexClothBakeDetails : public IDetailCustomization
{
public:
	static TSharedRef<IDetailCustomization> MakeInstance() { return MakeShared<FVertexClothBakeDetails>(); }
	virtual void CustomizeDetails(IDetailLayoutBuilder& Layout) override;

private:
	void AddRegions(class IDetailCategoryBuilder& Cat, IDetailLayoutBuilder& Layout, class UVertexClothBakeAsset& Asset);
};
