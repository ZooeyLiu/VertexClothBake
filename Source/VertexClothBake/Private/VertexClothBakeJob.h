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
class USkeletalMesh;
class USkeletalMeshComponent;
class UVertexClothBakeAsset;
class FLevelEditorViewportClient;
namespace VertexClothBake { struct FTrial; }

class FVertexClothBakeJob
{
public:
	static FVertexClothBakeJob& Get();

	bool Start(UVertexClothBakeAsset& Asset, FString& OutError) { return Launch(Asset, nullptr, OutError); }
	/** Only the cloth of a few keys; shown beside the trial before it. Creates no assets. */
	bool StartTrial(UVertexClothBakeAsset& Asset, FString& OutError);
	void ToggleTrial(UVertexClothBakeAsset& Asset);
	static FLevelEditorViewportClient* ViewClient();
	/** Every new preview stands at the origin of the level; the view is set in front of it once, when it opens. */
	static FTransform Stage() { return FTransform(FRotator(0.f, 90.f, 0.f)); }
	/** Looks from the front at the point this far to the right of the place, at half the height, and shows this much to each side of it. */
	static void LookAtStage(const FTransform& Place, float Side, float Half, float Top);
	static float TopOf(const USkeletalMesh* Mesh);
	/** Where the coloured areas stand: right of the preview, also when that is opened later. */
	FTransform Beside() const;
	bool IsTrial() const { return HasPreview() && TrialCloth.IsValid(); }
	FString GetTrialText() const { return IsTrial() ? TrialText : FString(); }
	void Cancel();
	bool IsRunning() const { return Process.IsValid(); }
	void Tick();
	void Shutdown();
	void TogglePreview(UVertexClothBakeAsset& Asset);

	/** Controls of the preview; all of them do nothing when there is none. */
	bool HasPreview() const { return PreviewActor.IsValid() && PreviewBody.IsValid() && (PreviewGarment.IsValid() || TrialCloth.IsValid()); }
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
	/** First and last frame that can be shown; a trial covers only a part of the action. */
	int32 GetFirstFrame() const { return IsTrial() ? TrialFirst : 0; }
	int32 GetLastFrame() const { return IsTrial() ? TrialLast : AllFrames(); }
	void SetSpeed(float NewSpeed);
	float GetSpeed() const { return Speed; }
	FString GetPreviewName() const;

	static void Notify(const FString& Text, bool bSuccess);

private:
	bool Launch(UVertexClothBakeAsset& Asset, const VertexClothBake::FTrial* Trial, FString& OutError);
	bool ShowTrial(UVertexClothBakeAsset& Asset, FString& OutError);
	void HoldViewports(bool bHold);
	void Finish(const FString& Text, bool bSuccess);
	void SetText(const FString& Text);
	void SetFrameTime(float Time);
	bool AddCompare(UVertexClothBakeAsset& Asset);
	void RemoveCompare();
	void AddLabels(const FString& Left, const FString& Right);
	void PlaceLabels();
	AActor* OpenActor(bool& bOutNew);
	void Arrange();
	void HoldMiddle();
	int32 AllFrames() const;
	float TimeOf(int32 Frame) const;
	TArray<USkeletalMeshComponent*> Players() const;

	FProcHandle Process;
	FString JobDir;
	TWeakObjectPtr<UVertexClothBakeAsset> Owner;
	TSharedPtr<SNotificationItem> Toast;
	double CancelTime = 0.;
	double LastPoll = 0.;
	bool bTrialRuns = false;

	bool bPaused = false;
	float Speed = 1.f;
	TWeakObjectPtr<UAnimSequence> PreviewAnim;
	TWeakObjectPtr<AActor> PreviewActor;
	TWeakObjectPtr<USkeletalMeshComponent> PreviewBody;
	TWeakObjectPtr<USkeletalMeshComponent> PreviewGarment;

	TWeakObjectPtr<UVertexClothBakeCloth> TrialCloth;
	int32 TrialFirst = 0, TrialLast = 0;
	FString TrialText;

	bool bCompare = false;
	float Distance = -1.f;
	TWeakObjectPtr<USkeletalMeshComponent> CompareBody;
	TWeakObjectPtr<UVertexClothBakeCloth> CompareCloth;
	TArray<TWeakObjectPtr<UTextRenderComponent>> Labels;
	FName LabelBone;
	float LabelHeight = 0.f;
	float StageTop = 0.f;
	FVector BodyStart = FVector::ZeroVector;        // where the action puts the body in the first shown frame
};
