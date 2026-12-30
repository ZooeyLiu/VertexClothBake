// VertexClothBake - the one background job of this editor session, and the temporary preview actor.
#pragma once

#include "CoreMinimal.h"
#include "HAL/PlatformProcess.h"
#include "UObject/WeakObjectPtr.h"

class AActor;
class SNotificationItem;
class UAnimSequence;
class UTextRenderComponent;
class UVertexClothBakeCloth;
class USkeletalMeshComponent;
class UVertexClothBakeAsset;

class FVertexClothBakeJob
{
public:
	static FVertexClothBakeJob& Get();

	bool Start(UVertexClothBakeAsset& Asset, FString& OutError);
	void Cancel();
	bool IsRunning() const { return Process.IsValid(); }
	void Tick();
	void Shutdown();
	void TogglePreview(UVertexClothBakeAsset& Asset);

	/** Controls of the preview; all of them do nothing when there is none. */
	bool HasPreview() const { return PreviewActor.IsValid() && PreviewBody.IsValid() && PreviewGarment.IsValid(); }
	/** Shows result Asset.PreviewIndex; an open preview keeps its place, speed and pause. */
	bool ShowPreview(UVertexClothBakeAsset& Asset);
	void ClosePreview();
	/** Second character beside the first one that wears the simulated points themselves. */
	void ToggleCompare(UVertexClothBakeAsset& Asset);
	bool IsComparing() const { return HasPreview() && CompareCloth.IsValid(); }
	float GetDistance() const { return IsComparing() ? Distance : -1.f; }
	void SetPlaying(bool bPlay);
	bool IsPlaying() const { return HasPreview() && !bPaused; }
	void SetFrame(int32 Frame);
	int32 GetFrame() const;
	int32 GetLastFrame() const;
	void SetSpeed(float NewSpeed);
	float GetSpeed() const { return Speed; }
	FString GetPreviewName() const;

	static void Notify(const FString& Text, bool bSuccess);

private:
	void Finish(const FString& Text, bool bSuccess);
	void SetText(const FString& Text);
	void SetFrameTime(float Time);
	bool AddCompare(UVertexClothBakeAsset& Asset);
	void RemoveCompare();
	void PlaceLabels();
	TArray<USkeletalMeshComponent*> Players() const;

	FProcHandle Process;
	FString JobDir;
	TWeakObjectPtr<UVertexClothBakeAsset> Owner;
	TSharedPtr<SNotificationItem> Toast;
	double CancelTime = 0.;
	double LastPoll = 0.;

	bool bPaused = false;
	float Speed = 1.f;
	TWeakObjectPtr<UAnimSequence> PreviewAnim;
	TWeakObjectPtr<AActor> PreviewActor;
	TWeakObjectPtr<USkeletalMeshComponent> PreviewBody;
	TWeakObjectPtr<USkeletalMeshComponent> PreviewGarment;

	bool bCompare = false;
	float Distance = -1.f;
	TWeakObjectPtr<USkeletalMeshComponent> CompareBody;
	TWeakObjectPtr<UVertexClothBakeCloth> CompareCloth;
	TArray<TWeakObjectPtr<UTextRenderComponent>> Labels;
	FName LabelBone;
	float LabelHeight = 0.f;
};
