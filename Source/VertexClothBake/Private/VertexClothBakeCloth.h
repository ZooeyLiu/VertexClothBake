// VertexClothBake - shows the simulated points themselves next to the bone version.
#pragma once

#include "CoreMinimal.h"
#include "ProceduralMeshComponent.h"
#include "VertexClothBakeCloth.generated.h"

class USkeletalMesh;
class USkeletalMeshComponent;

/** The garment as a plain mesh whose points come from cloth_XX.bin. Hangs on the root bone of Body and follows its playback time. */
UCLASS(NotBlueprintable, Transient)
class UVertexClothBakeCloth : public UProceduralMeshComponent
{
	GENERATED_BODY()

public:
	/** Garment supplies triangles, UVs and materials, File the points. */
	bool Setup(USkeletalMesh* Garment, const FString& File, USkeletalMeshComponent* InBody, float InLength, FString& OutError, float InStart = 0.f);

	/** Mean distance in cm between these points and the bone-driven garment, over the points the simulation decides. -1 when it cannot be measured. */
	float DistanceTo(USkeletalMeshComponent* Garment) const;
	float DistanceTo(const UVertexClothBakeCloth& Other) const;

	UFUNCTION()
	void FollowBody();

private:
	struct FPart { int32 First = 0; TArray<int32> Triangles; TArray<FVector2D> UV[4]; TArray<FColor> Colors; };
	void Smooth(const TArray<FVector>& P, TArray<FVector>& Out) const;

	TWeakObjectPtr<USkeletalMeshComponent> Body;
	float Start = 0.f, Length = 0.f, Shown = -1.f;              // the points cover the playback time from Start to Start + Length
	int32 Keys = 0, Verts = 0;
	TArray<FPart> Parts;
	TArray<FVector> Points, Now, RestNormal, RestTangent, RestSmooth;
	TArray<bool> Flip;
	TArray<float> Moving;
	TArray<int32> Same;
};
