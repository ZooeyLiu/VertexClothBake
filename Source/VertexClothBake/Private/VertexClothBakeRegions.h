// VertexClothBake - bone chains of a garment, the areas made of them, and the coloured view of the areas.
#pragma once

#include "CoreMinimal.h"
#include "UObject/WeakObjectPtr.h"

class AActor;
class UVertexClothBakeAsset;

namespace VertexClothBake
{
	/** All garment bones below one bone of the character. Named by its first bone. */
	struct FChain
	{
		FName Name;
		FName Hang;                 // the character's bone it hangs on
		int32 Bones = 0;            // that carry cloth or have such a bone below them
		int32 Vertices = 0;         // that follow this chain by more than half
		bool bSeparate = false;     // moves a piece of cloth that is not connected to anything held by the body, like a ribbon
	};

	/** The same rules as in Tools/vcb_io.py and vcb_sim.py. Chains without any weight are left out. OutOwner: for every vertex of LOD 0 the index of its strongest chain, or -1 when it only follows the body. */
	bool FindChains(const UVertexClothBakeAsset& Asset, TArray<FChain>& Out, TArray<int32>& OutOwner, FString& OutError);

	/** Name of the area a chain belongs to when nobody has said anything. */
	FString AutoName(const FChain& Chain);
}

/** One temporary character in its reference pose with the garment painted by area. Never saved. */
class FVertexClothBakeRegionView
{
public:
	static FVertexClothBakeRegionView& Get();
	void Toggle(const UVertexClothBakeAsset& Asset);
	bool IsOpen(const UVertexClothBakeAsset* Asset = nullptr) const { return Actor.IsValid() && (!Asset || Owner == Asset); }
	/** Marks one chain and opens the view when needed. The marked one again, or None, takes the mark away. */
	void Mark(const UVertexClothBakeAsset& Asset, FName Chain);
	FName GetMarked() const { return Actor.IsValid() ? Marked : NAME_None; }
	void Refresh();
	void Close();

private:
	bool Build(const UVertexClothBakeAsset& Asset);
	TWeakObjectPtr<AActor> Actor;
	TWeakObjectPtr<const UVertexClothBakeAsset> Owner;
	FName Marked;
};
