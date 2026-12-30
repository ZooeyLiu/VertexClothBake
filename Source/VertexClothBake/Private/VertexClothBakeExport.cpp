// VertexClothBake - assets -> job files, job files -> animation.
#include "VertexClothBakeExport.h"
#include "VertexClothBakeAsset.h"
#include "VertexClothBakeRegions.h"

#include "Animation/AnimSequence.h"
#include "Animation/AnimSingleNodeInstance.h"
#include "AssetRegistryModule.h"
#include "AssetToolsModule.h"
#include "Components/SkeletalMeshComponent.h"
#include "Engine/SkeletalMesh.h"
#include "HAL/FileManager.h"
#include "Misc/FileHelper.h"
#include "Misc/PackageName.h"
#include "Misc/Paths.h"
#include "PreviewScene.h"
#include "Rendering/SkeletalMeshLODModel.h"
#include "Rendering/SkeletalMeshModel.h"
#include "Serialization/JsonSerializer.h"

DEFINE_LOG_CATEGORY_STATIC(LogVertexClothBake, Log, All);

namespace
{
	void Put(TArray<uint8>& Out, const void* Data, int32 Bytes) { Out.Append(static_cast<const uint8*>(Data), Bytes); }
	void Put(TArray<uint8>& Out, const FVector& V) { const float F[3] = { V.X, V.Y, V.Z }; Put(Out, F, sizeof(F)); }
	void Put(TArray<uint8>& Out, const FTransform& T)
	{
		const FQuat Q = T.GetRotation(); const FVector P = T.GetTranslation(), S = T.GetScale3D();
		const float F[10] = { Q.X, Q.Y, Q.Z, Q.W, P.X, P.Y, P.Z, S.X, S.Y, S.Z };
		Put(Out, F, sizeof(F));
	}

	bool SaveJson(const FString& File, const TSharedRef<FJsonObject>& Json)
	{
		FString Text;
		return FJsonSerializer::Serialize(Json, TJsonWriterFactory<>::Create(&Text)) && FFileHelper::SaveStringToFile(Text, *File, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM);
	}

	TArray<TSharedPtr<FJsonValue>> Names(const TArray<FName>& In)
	{
		TArray<TSharedPtr<FJsonValue>> Out;
		for (const FName& N : In) { Out.Add(MakeShared<FJsonValueString>(N.ToString())); }
		return Out;
	}

	/** LOD 0 as imported: positions, triangles, weights, then the reference pose of every bone. */
	TSharedPtr<FJsonObject> WriteMesh(USkeletalMesh* Mesh, const FString& JobDir, const FString& FileName, FString& OutError)
	{
		const FSkeletalMeshModel* Model = Mesh->GetImportedModel();
		if (!Model || Model->LODModels.Num() == 0) { OutError = FString::Printf(TEXT("%s 没有可读取的 LOD0 网格数据。"), *Mesh->GetName()); return nullptr; }
		const FSkeletalMeshLODModel& LOD = Model->LODModels[0];
		TArray<uint8> P, T, B, W; int32 NumV = 0, NumT = 0;
		TArray<int32> Remap; Remap.Init(INDEX_NONE, LOD.NumVertices);
		for (const FSkelMeshSection& Section : LOD.Sections)
		{
			if (Section.bDisabled || Section.SoftVertices.Num() == 0) { continue; }
			for (int32 I = 0; I < Section.SoftVertices.Num(); ++I)
			{
				const FSoftSkinVertex& V = Section.SoftVertices[I];
				Remap[Section.BaseVertexIndex + I] = NumV++;
				Put(P, V.Position);
				for (int32 K = 0; K < MAX_TOTAL_INFLUENCES; ++K)
				{
					const float Weight = V.InfluenceWeights[K] / 255.f;
					const int32 Bone = Weight > 0.f && Section.BoneMap.IsValidIndex(V.InfluenceBones[K]) ? Section.BoneMap[V.InfluenceBones[K]] : 0;
					Put(B, &Bone, sizeof(Bone)); Put(W, &Weight, sizeof(Weight));
				}
			}
		}
		for (const FSkelMeshSection& Section : LOD.Sections)
		{
			if (Section.bDisabled || Section.SoftVertices.Num() == 0) { continue; }
			for (uint32 I = 0; I < Section.NumTriangles * 3; I += 3)
			{
				int32 Tri[3]; bool bValid = true;
				for (int32 K = 0; K < 3; ++K) { const uint32 Index = LOD.IndexBuffer[Section.BaseIndex + I + K]; Tri[K] = Remap.IsValidIndex(Index) ? Remap[Index] : INDEX_NONE; bValid &= Tri[K] != INDEX_NONE; }
				if (bValid) { Put(T, Tri, sizeof(Tri)); ++NumT; }
			}
		}
		if (NumV == 0 || NumT == 0) { OutError = FString::Printf(TEXT("%s 的 LOD0 是空的。"), *Mesh->GetName()); return nullptr; }

		TArray<uint8> All; All.Append(P); All.Append(T); All.Append(B); All.Append(W);
		const FReferenceSkeleton& Ref = Mesh->RefSkeleton; TArray<TSharedPtr<FJsonValue>> Bones;
		for (int32 I = 0; I < Ref.GetNum(); ++I)
		{
			Put(All, Ref.GetRefBonePose()[I]);
			auto Bone = MakeShared<FJsonObject>(); Bone->SetStringField(TEXT("name"), Ref.GetBoneName(I).ToString()); Bone->SetNumberField(TEXT("parent"), Ref.GetParentIndex(I)); Bones.Add(MakeShared<FJsonValueObject>(Bone));
		}
		if (!FFileHelper::SaveArrayToFile(All, *(JobDir / FileName))) { OutError = TEXT("无法写入任务文件夹：") + JobDir; return nullptr; }
		auto Info = MakeShared<FJsonObject>();
		Info->SetStringField(TEXT("asset"), Mesh->GetPathName()); Info->SetStringField(TEXT("file"), FileName); Info->SetNumberField(TEXT("vertices"), NumV); Info->SetNumberField(TEXT("triangles"), NumT);
		Info->SetNumberField(TEXT("influences"), MAX_TOTAL_INFLUENCES); Info->SetArrayField(TEXT("bones"), Bones);
		return Info;
	}

	/** A component that shows exactly the pose of a sequence: LOD 0, no post-process blueprint, no update skipping. */
	USkeletalMeshComponent* MakePoser(FPreviewScene& Scene, USkeletalMesh* Mesh, UAnimSequence* Anim)
	{
		USkeletalMeshComponent* Comp = NewObject<USkeletalMeshComponent>(GetTransientPackage());
		Comp->SetDisablePostProcessBlueprint(true);
		Comp->SetSkeletalMesh(Mesh);
		Comp->bEnableUpdateRateOptimizations = false;
		Comp->VisibilityBasedAnimTickOption = EVisibilityBasedAnimTickOption::AlwaysTickPoseAndRefreshBones;
		Comp->SetForcedLOD(1);
		Scene.AddComponent(Comp, FTransform::Identity);
		Comp->SetComponentSpaceTransformsDoubleBuffering(false);
		Comp->SetAnimationMode(EAnimationMode::AnimationSingleNode);
		Comp->SetAnimation(Anim);
		return Comp->GetSingleNodeInstance() ? Comp : nullptr;
	}

	void Pose(USkeletalMeshComponent* Comp, float Time)
	{
		Comp->SetPosition(Time, false);
		Comp->TickAnimation(0.f, false);
		Comp->RefreshBoneTransforms(nullptr);
	}

	/** Angle between two rotations in degrees; exact near zero, where the usual acos is not. */
	float Angle(const FQuat& A, const FQuat& B) { const FQuat D = A.Inverse() * B; return FMath::RadiansToDegrees(2.f * FMath::Atan2(FVector(D.X, D.Y, D.Z).Size(), FMath::Abs(D.W))); }

	/** Players hold the root still for these sequences and hand its travel to the character instead. The cloth has to feel that travel. */
	bool IsRootHeld(const UAnimSequence* Anim) { return Anim->bEnableRootMotion || Anim->bForceRootLock; }

	float KeyTime(const UAnimSequence* Anim, int32 Key, int32 Keys) { return Anim->SequenceLength * Key / FMath::Max(1, Keys - 1); }

	/** A name that is still free. The engine alone would count up a number at the end (JZ8_05 -> JZ8_06), and that is the name of another action. */
	void FreeName(const FString& Wanted, FString& OutPackage, FString& OutAsset)
	{
		IAssetTools& Tools = FModuleManager::LoadModuleChecked<FAssetToolsModule>("AssetTools").Get(); const FString Short = FPackageName::GetLongPackageAssetName(Wanted);
		for (int32 I = 1; I < 1000; ++I)
		{
			const FString End = I > 1 ? FString::Printf(TEXT("_bake%d"), I) : FString(); Tools.CreateUniqueAssetName(Wanted + End, TEXT(""), OutPackage, OutAsset);
			if (OutAsset == Short + End) { return; }
		}
	}
}

FString VertexClothBake::MakeOutputName(const UVertexClothBakeAsset& Asset, int32 Row)
{
	const bool bGarment = Row == INDEX_NONE; const int32 Num = Asset.Clips.Num(), Index = bGarment ? 0 : Row; if (!Asset.Clips.IsValidIndex(Index)) { return FString(); }
	const FVertexClothBakeClip& Clip = Asset.Clips[Index]; if (!bGarment && !Clip.OutputName.IsEmpty()) { return Clip.OutputName; }
	FString Prefix = Asset.NamePrefix.TrimStartAndEnd(), Suffix = Asset.NameSuffix.TrimStartAndEnd(); while (Prefix.RemoveFromEnd(TEXT("_"))) {} while (Suffix.RemoveFromStart(TEXT("_"))) {}
	TArray<FString> Parts = { Prefix, bGarment && Asset.GarmentMesh ? Asset.GarmentMesh->GetName() : FString(), !Asset.bNameFromAnimation ? Suffix : Clip.Animation ? Clip.Animation->GetName() : FString() };
	Parts.RemoveAll([](const FString& P) { return P.IsEmpty(); });
	if (Num > 1 && Parts.Num() && bGarment) { Parts.Add(FString::Printf(TEXT("%dAnims"), Num)); }
	else if (Num > 1 && Parts.Num() && !Asset.bNameFromAnimation) { Parts.Add(FString::Printf(TEXT("%02d"), Row + 1)); }
	return FString::Join(Parts, TEXT("_"));
}

bool VertexClothBake::LoadJson(const FString& File, TSharedPtr<FJsonObject>& Out)
{
	FString Text;
	return FFileHelper::LoadFileToString(Text, *File, FFileHelper::EHashOptions::None, FILEREAD_AllowWrite) && FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Text), Out) && Out.IsValid();
}

void VertexClothBake::CompareTrials(const FString& Before, const FString& Now, FString& OutLabel, FString& OutText)
{
	struct FRow { FString Label, Text, Value; };
	struct FKey { const TCHAR* Key; const TCHAR* Label; const TCHAR* Text; float Scale; };
	static const FKey Keys[] = { { TEXT("fixed_below"), TEXT("Fixed %"), TEXT("固定程度 %"), 100.f }, { TEXT("slack"), TEXT("Slack"), TEXT("松动范围"), 1.f }, { TEXT("hold"), TEXT("Hold"), TEXT("牵引强度"), 1.f }, { TEXT("floating"), TEXT("Ribbon sim"), TEXT("模拟飘带等独立布片"), 1.f }, { TEXT("density"), TEXT("Weight"), TEXT("布料重量"), 1.f },
		{ TEXT("stretch"), TEXT("Stretch"), TEXT("拉伸硬度"), 1.f }, { TEXT("bend"), TEXT("Bend"), TEXT("弯曲硬度"), 1.f }, { TEXT("damping"), TEXT("Damping"), TEXT("布料阻尼"), 1.f }, { TEXT("drag"), TEXT("Drag"), TEXT("空气阻力"), 1.f }, { TEXT("friction"), TEXT("Friction"), TEXT("摩擦"), 1.f }, { TEXT("margin"), TEXT("Thickness"), TEXT("碰撞厚度"), 1.f },
		{ TEXT("air_flow"), TEXT("Wind"), TEXT("气流"), 1.f }, { TEXT("quality"), TEXT("Quality"), TEXT("精度"), 1.f }, { TEXT("float_root"), TEXT("Loose 1 %"), TEXT("第一节放松 %"), 100.f }, { TEXT("float_next"), TEXT("Loose 2 %"), TEXT("第二节放松 %"), 100.f }, { TEXT("fixed_bones"), TEXT("Fixed bones"), TEXT("强制跟随身体的骨骼"), 1.f }, { TEXT("free_bones"), TEXT("Free bones"), TEXT("强制自由的骨骼"), 1.f } };
	auto Say = [](const TSharedPtr<FJsonValue>& V, float Scale) -> FString
	{
		if (!V.IsValid()) { return TEXT("-"); }
		if (V->Type == EJson::Number) { return FString::SanitizeFloat(FMath::RoundToDouble(V->AsNumber() * Scale * 1000.) / 1000., 0); }
		if (V->Type == EJson::Boolean) { return V->AsBool() ? TEXT("on") : TEXT("off"); }
		if (V->Type == EJson::Array) { TArray<FString> Parts; for (const auto& X : V->AsArray()) { Parts.Add(X->Type == EJson::Number ? FString::SanitizeFloat(FMath::RoundToDouble(X->AsNumber() * 1000.) / 1000., 0) : X->AsString()); } return Parts.Num() ? FString::Join(Parts, TEXT(" ")) : TEXT("-"); }
		return V->AsString();
	};
	auto Read = [&Say](const FString& Dir, TMap<FString, FRow>& Out)
	{
		TSharedPtr<FJsonObject> Request; if (!LoadJson(Dir / TEXT("request.json"), Request)) { return false; }
		const TSharedPtr<FJsonObject> Set = Request->GetObjectField(TEXT("settings")); for (const FKey& K : Keys) { if (const TSharedPtr<FJsonValue> V = Set->TryGetField(K.Key)) { Out.Add(K.Key, { K.Label, K.Text, Say(V, K.Scale) }); } }
		const TArray<TSharedPtr<FJsonValue>>* Areas = nullptr;
		if (Set->TryGetArrayField(TEXT("regions"), Areas))
		{
			for (int32 I = 0; I < Areas->Num(); ++I)
			{
				const TSharedPtr<FJsonObject> Area = (*Areas)[I]->AsObject(), Own = Area->GetObjectField(TEXT("set")); const FString Name = Area->GetStringField(TEXT("name"));
				for (const FKey& K : Keys) { if (const TSharedPtr<FJsonValue> V = Own->TryGetField(K.Key)) { Out.Add(Name + TEXT("/") + K.Key, { FString::Printf(TEXT("Area %d "), I + 1) + K.Label, Name + TEXT(" ") + K.Text, Say(V, K.Scale) }); } }
				Out.Add(Name + TEXT("/chains"), { FString::Printf(TEXT("Area %d chains"), I + 1), Name + TEXT(" 的骨骼链"), Say(Area->TryGetField(TEXT("chains")), 1.f) });
			}
		}
		return true;
	};
	OutLabel.Reset(); OutText.Reset(); TMap<FString, FRow> A, B; if (!Read(Before, A) || !Read(Now, B)) { return; }
	TArray<FString> All, Label, Text; B.GetKeys(All); for (const auto& Row : A) { All.AddUnique(Row.Key); }
	for (const FString& K : All)
	{
		const FRow* X = A.Find(K); const FRow* Y = B.Find(K); if (X && Y && X->Value == Y->Value) { continue; }
		const FRow& Any = Y ? *Y : *X; const bool bLong = K.EndsWith(TEXT("chains")) || K.EndsWith(TEXT("_bones")); const FString From = X ? X->Value : TEXT("-"), To = Y ? Y->Value : TEXT("-");
		Label.Add(bLong ? Any.Label + TEXT(" changed") : FString::Printf(TEXT("%s %s > %s"), *Any.Label, *From, *To)); Text.Add(bLong ? Any.Text + TEXT("变了") : FString::Printf(TEXT("%s %s → %s"), *Any.Text, *From, *To));
	}
	if (Label.Num() > 3) { const int32 More = Label.Num() - 3; Label.SetNum(3); Label.Add(FString::Printf(TEXT("+%d more"), More)); }
	OutLabel = Label.Num() ? FString::Join(Label, TEXT("\n")) : TEXT("same settings"); OutText = Text.Num() ? FString::Join(Text, TEXT("；")) : TEXT("参数没有变");
}

bool VertexClothBake::WriteJob(const UVertexClothBakeAsset& Asset, const FString& JobDir, FString& OutError, const FTrial* Trial)
{
	if (!Asset.CharacterMesh) { OutError = TEXT("请选择角色网格体。"); return false; }
	if (!Asset.GarmentMesh) { OutError = TEXT("请选择衣服网格体。"); return false; }
	if (Asset.GarmentMesh == Asset.CharacterMesh) { OutError = TEXT("角色网格体和衣服网格体是同一个，请分别选择。"); return false; }
	if (!Asset.GarmentMesh->Skeleton) { OutError = TEXT("衣服网格体没有骨架。"); return false; }
	if (const FSkeletalMeshModel* Model = Asset.GarmentMesh->GetImportedModel())
	{
		int32 Most = 0;
		for (const FSkeletalMeshLODModel& LOD : Model->LODModels) { for (const FSkelMeshSection& Section : LOD.Sections) { if (!Section.bDisabled) { Most = FMath::Max(Most, Section.BoneMap.Num()); } } }
		if (Most > MaxSectionBones) { OutError = FString::Printf(TEXT("这件衣服有一个材质分段用了 %d 根骨骼，手机渲染（ES3.1）最多 %d 根，超过就整件不显示。请把衣服分成两个材质，或者减少骨骼。"), Most, MaxSectionBones); return false; }
	}
	if (Asset.Clips.Num() == 0) { OutError = TEXT("动画列表是空的，请至少添加一个角色动画。"); return false; }
	if (Trial && !Asset.Clips.IsValidIndex(Trial->Clip)) { OutError = FString::Printf(TEXT("“试算第几个动画”填的是 %d，动画列表只有 0～%d。"), Trial->Clip, Asset.Clips.Num() - 1); return false; }
	const FString Folder = Asset.OutputFolder.Path; FText Reason;
	if (!Folder.StartsWith(TEXT("/Game/")) || !FPackageName::IsValidLongPackageName(Folder / TEXT("Name"), false, &Reason)) { OutError = TEXT("输出文件夹要以 /Game/ 开头，现在是：") + Folder; return false; }
	for (int32 I = 0; I < Asset.Clips.Num(); ++I)
	{
		if (Trial && I != Trial->Clip) { continue; }
		const UAnimSequence* Anim = Asset.Clips[I].Animation; const FString Row = FString::Printf(TEXT("动画列表第 %d 行"), I + 1);
		if (!Anim) { OutError = Row + TEXT("没有选择动画。"); return false; }
		if (Anim->IsValidAdditive()) { OutError = Row + TEXT("是叠加动画，不能单独烘焙：") + Anim->GetName(); return false; }
		if (Anim->GetSkeleton() != Asset.CharacterMesh->Skeleton) { OutError = Row + TEXT("和角色网格体的骨架不一致：") + Anim->GetName(); return false; }
		if (Anim->GetRawNumberOfFrames() < 3 || Anim->SequenceLength <= 0.f) { OutError = Row + TEXT("太短，至少要 3 帧：") + Anim->GetName(); return false; }
		if (Trial && FMath::Min(Trial->Last, Anim->GetRawNumberOfFrames() - 1) - Trial->First < 2) { OutError = FString::Printf(TEXT("试算的帧范围不对：填的是第 %d～%d 帧，这个动画只有 0～%d 帧，至少要选 3 帧。"), Trial->First, Trial->Last, Anim->GetRawNumberOfFrames() - 1); return false; }
		const FString Name = MakeOutputName(Asset, I); if (Trial) { continue; }
		if (Name.IsEmpty()) { OutError = TEXT("“2 输出”的名字前缀和自定义后缀都是空的，请至少填一个。"); return false; }
		if (!FName::IsValidXName(Name, INVALID_OBJECTNAME_CHARACTERS INVALID_LONGPACKAGE_CHARACTERS, &Reason)) { OutError = Row + TEXT("的输出名字含有不能用的字符（例如空格、点、斜杠）：") + Name; return false; }
	}
	const FString GarmentName = MakeOutputName(Asset, INDEX_NONE);
	if (!Trial && Asset.bOptimiseWeights && !FName::IsValidXName(GarmentName, INVALID_OBJECTNAME_CHARACTERS INVALID_LONGPACKAGE_CHARACTERS, &Reason)) { OutError = TEXT("名字前缀或后缀含有不能用的字符（例如空格、点、斜杠）：") + GarmentName; return false; }
	TArray<TSharedPtr<FJsonValue>> Regions;
	if (Asset.Regions.Num())
	{
		TArray<FChain> Chains; TArray<int32> Vertex; if (!FindChains(Asset, Chains, Vertex, OutError)) { return false; }
		TSet<FName> Taken;
		for (int32 I = 0; I < Asset.Regions.Num(); ++I)
		{
			const FVertexClothBakeRegion& R = Asset.Regions[I]; const FString Name = R.Name.IsEmpty() ? FString::Printf(TEXT("区域 %d"), I + 1) : R.Name; if (!R.Chains.Num()) { continue; }
			for (const FName& C : R.Chains)
			{
				if (!Chains.ContainsByPredicate([&C](const FChain& X) { return X.Name == C; })) { OutError = FString::Printf(TEXT("区域“%s”里的骨骼链 %s 不在这件衣服上，请重新点一次“自动分区”。"), *Name, *C.ToString()); return false; }
				bool bTwice = false; Taken.Add(C, &bTwice); if (bTwice) { OutError = FString::Printf(TEXT("骨骼链 %s 放进了两个区域，请只留一个。"), *C.ToString()); return false; }
			}
			auto Own = MakeShared<FJsonObject>(); auto Put1 = [&Own](bool bOn, const TCHAR* Key, double Value) { if (bOn) { Own->SetNumberField(Key, Value); } };
			Put1(R.bDensity, TEXT("density"), R.Density); Put1(R.bStretch, TEXT("stretch"), R.Stretch); Put1(R.bBend, TEXT("bend"), R.Bend); Put1(R.bDamping, TEXT("damping"), R.Damping); Put1(R.bDrag, TEXT("drag"), R.Drag); Put1(R.bHold, TEXT("hold"), R.Hold); Put1(R.bSlack, TEXT("slack"), R.Slack);
			Put1(R.bFixedBelow, TEXT("fixed_below"), R.FixedBelowPercent / 100.); Put1(R.bFirstLoose, TEXT("float_root"), R.FirstLoose / 100.); Put1(R.bSecondLoose, TEXT("float_next"), R.SecondLoose / 100.); Put1(R.bBoneSmooth, TEXT("smooth"), R.BoneSmooth);
			auto Json = MakeShared<FJsonObject>(); Json->SetStringField(TEXT("name"), Name); Json->SetArrayField(TEXT("chains"), Names(R.Chains)); Json->SetObjectField(TEXT("set"), Own); Regions.Add(MakeShared<FJsonValueObject>(Json));
		}
	}
	if (!IFileManager::Get().MakeDirectory(*JobDir, true)) { OutError = TEXT("无法创建任务文件夹：") + JobDir; return false; }

	const TSharedPtr<FJsonObject> Character = WriteMesh(Asset.CharacterMesh, JobDir, TEXT("character.bin"), OutError); if (!Character.IsValid()) { return false; }
	const TSharedPtr<FJsonObject> Garment = WriteMesh(Asset.GarmentMesh, JobDir, TEXT("garment.bin"), OutError); if (!Garment.IsValid()) { return false; }

	FPreviewScene Scene(FPreviewScene::ConstructionValues().SetCreatePhysicsScene(false)); TArray<TSharedPtr<FJsonValue>> Clips;
	for (int32 I = 0; I < Asset.Clips.Num(); ++I)
	{
		if (Trial && I != Trial->Clip) { continue; }
		const FVertexClothBakeClip& Clip = Asset.Clips[I]; UAnimSequence* Anim = Clip.Animation; const int32 Keys = Anim->GetRawNumberOfFrames(), First = Trial ? Trial->First : 0, Last = Trial ? FMath::Min(Trial->Last, Keys - 1) : Keys - 1;
		USkeletalMeshComponent* Comp = MakePoser(Scene, Asset.CharacterMesh, Anim);
		if (!Comp) { OutError = TEXT("角色无法播放这个动画：") + Anim->GetName(); return false; }
		TArray<uint8> Data;
		for (int32 K = First; K <= Last; ++K)
		{
			Pose(Comp, KeyTime(Anim, K, Keys));
			TArray<FTransform> Local = Comp->GetBoneSpaceTransforms();
			if (Local.Num() != Asset.CharacterMesh->RefSkeleton.GetNum()) { OutError = TEXT("读取动画姿势失败：") + Anim->GetName(); return false; }
			if (IsRootHeld(Anim)) { Local[0] = Anim->ExtractRootTrackTransform(KeyTime(Anim, K, Keys), nullptr); }
			for (const FTransform& T : Local) { Put(Data, T); }
		}
		Scene.RemoveComponent(Comp);
		const FString File = FString::Printf(TEXT("clip_%02d.bin"), Clips.Num());
		if (!FFileHelper::SaveArrayToFile(Data, *(JobDir / File))) { OutError = TEXT("无法写入任务文件夹：") + JobDir; return false; }
		auto Info = MakeShared<FJsonObject>(); const float RateScale = Anim->RateScale > 0.f ? Anim->RateScale : 1.f;
		Info->SetStringField(TEXT("name"), Anim->GetName()); Info->SetStringField(TEXT("asset"), Anim->GetPathName()); Info->SetStringField(TEXT("file"), File); Info->SetNumberField(TEXT("keys"), Last - First + 1);
		if (Trial) { Info->SetNumberField(TEXT("first"), First); Info->SetNumberField(TEXT("all_keys"), Keys); }
		Info->SetNumberField(TEXT("rate"), double(Keys - 1) / Anim->SequenceLength * RateScale);          // the speed it is seen at decides how the cloth moves
		Info->SetStringField(TEXT("mode"), Trial ? TEXT("once") : Clip.Playback == EVertexClothPlayback::Loop ? TEXT("loop") : Clip.Playback == EVertexClothPlayback::Once ? TEXT("once") : TEXT("auto"));
		Info->SetStringField(TEXT("output"), MakeOutputName(Asset, I));
		Clips.Add(MakeShared<FJsonValueObject>(Info));
	}

	auto Set = MakeShared<FJsonObject>();
	Set->SetStringField(TEXT("quality"), Trial && Trial->bFast ? TEXT("draft") : Asset.Quality == EVertexClothQuality::Preview ? TEXT("preview") : Asset.Quality == EVertexClothQuality::Fine ? TEXT("fine") : TEXT("standard"));
	Set->SetNumberField(TEXT("fixed_below"), Asset.FixedBelowPercent / 100.); Set->SetNumberField(TEXT("hold"), Asset.Hold); Set->SetNumberField(TEXT("slack"), Asset.Slack); Set->SetBoolField(TEXT("optimise_weights"), Asset.bOptimiseWeights); Set->SetBoolField(TEXT("floating"), Asset.bSimulateFloating); Set->SetNumberField(TEXT("density"), Asset.Density); Set->SetNumberField(TEXT("stretch"), Asset.Stretch);
	Set->SetNumberField(TEXT("bend"), Asset.Bend); Set->SetNumberField(TEXT("drag"), Asset.Drag); Set->SetNumberField(TEXT("damping"), Asset.Damping); Set->SetNumberField(TEXT("friction"), Asset.Friction); Set->SetNumberField(TEXT("margin"), Asset.CollisionMargin);
	Set->SetArrayField(TEXT("air_flow"), { MakeShared<FJsonValueNumber>(Asset.AirFlow.X), MakeShared<FJsonValueNumber>(Asset.AirFlow.Y), MakeShared<FJsonValueNumber>(Asset.AirFlow.Z) });
	Set->SetNumberField(TEXT("loop_rounds"), Asset.LoopRounds); Set->SetNumberField(TEXT("smooth"), Asset.BoneSmooth); Set->SetNumberField(TEXT("clearance"), Asset.Clearance);
	Set->SetArrayField(TEXT("fixed_bones"), Names(Asset.FixedBones)); Set->SetArrayField(TEXT("free_bones"), Names(Asset.FreeBones));

	if (Regions.Num()) { Set->SetArrayField(TEXT("regions"), Regions); }

	auto Request = MakeShared<FJsonObject>(); Request->SetNumberField(TEXT("version"), 1); Request->SetStringField(TEXT("output_folder"), Folder); Request->SetStringField(TEXT("garment_output"), GarmentName); Request->SetObjectField(TEXT("settings"), Set);
	Request->SetObjectField(TEXT("character"), Character); Request->SetObjectField(TEXT("garment"), Garment); Request->SetArrayField(TEXT("clips"), Clips);
	if (!SaveJson(JobDir / TEXT("request.json"), Request)) { OutError = TEXT("无法写入任务文件夹：") + JobDir; return false; }
	return true;
}

bool VertexClothBake::ReadJob(const FString& JobDir, TArray<FVertexClothBakeResult>& OutResults, FString& OutNote, FString& OutError)
{
	TSharedPtr<FJsonObject> Request, Status;
	if (!LoadJson(JobDir / TEXT("request.json"), Request) || !LoadJson(JobDir / TEXT("status.json"), Status)) { OutError = TEXT("任务文件夹不完整：") + JobDir; return false; }
	if (Status->GetStringField(TEXT("state")) != TEXT("done")) { OutError = TEXT("上次任务没有算完，没有可以载入的结果。"); return false; }
	const FString GarmentPath = Request->GetObjectField(TEXT("garment"))->GetStringField(TEXT("asset")); USkeletalMesh* Garment = LoadObject<USkeletalMesh>(nullptr, *GarmentPath);
	if (!Garment || !Garment->Skeleton) { OutError = TEXT("找不到衣服网格体：") + GarmentPath; return false; }
	const FReferenceSkeleton& Ref = Garment->RefSkeleton; const int32 Bones = Ref.GetNum(); const auto& BoneRows = Request->GetObjectField(TEXT("garment"))->GetArrayField(TEXT("bones"));
	bool bSame = BoneRows.Num() == Bones;
	for (int32 I = 0; bSame && I < Bones; ++I) { bSame = Ref.GetBoneName(I).ToString() == BoneRows[I]->AsObject()->GetStringField(TEXT("name")); }
	if (!bSame) { OutError = TEXT("衣服的骨骼在烘焙之后被改过，结果对不上了，请重新烘焙。"); return false; }

	FPreviewScene Scene(FPreviewScene::ConstructionValues().SetCreatePhysicsScene(false)); float WorstCm = 0.f, WorstDeg = 0.f; TArray<FString> Failures;
	const TSharedPtr<FJsonObject>* Weights = nullptr; USkeletalMesh* Wear = Garment;                               // the garment the animations are made for
	if (Status->TryGetObjectField(TEXT("weights"), Weights))
	{
		FString PackageName, AssetName, Wanted; if (!Request->TryGetStringField(TEXT("garment_output"), Wanted) || Wanted.IsEmpty()) { Wanted = Garment->GetName() + TEXT("_VBaked"); }          // jobs from before the prefix
		FreeName(Request->GetStringField(TEXT("output_folder")) / Wanted, PackageName, AssetName);
		Wear = MakeWeightedCopy(Garment, JobDir / (*Weights)->GetStringField(TEXT("file")), PackageName, AssetName, OutError); if (!Wear) { return false; }
		FAssetRegistryModule::AssetCreated(Wear); UE_LOG(LogVertexClothBake, Display, TEXT("Created %s with new weights on %d vertices"), *PackageName, int32((*Weights)->GetNumberField(TEXT("count"))));
	}
	const auto& Rows = Status->GetArrayField(TEXT("clips")); const auto& Clips = Request->GetArrayField(TEXT("clips"));
	for (int32 C = 0; C < Rows.Num() && C < Clips.Num(); ++C)
	{
		const auto Row = Rows[C]->AsObject(), Clip = Clips[C]->AsObject(); const FString File = Row->GetStringField(TEXT("result")), Name = Clip->GetStringField(TEXT("name"));
		if (File.IsEmpty()) { Failures.Add(Name + TEXT("：") + Row->GetStringField(TEXT("error"))); continue; }
		UAnimSequence* Source = LoadObject<UAnimSequence>(nullptr, *Clip->GetStringField(TEXT("asset"))); const int32 Keys = int32(Clip->GetNumberField(TEXT("keys"))); TArray<uint8> Bytes;
		if (!Source || !FFileHelper::LoadFileToArray(Bytes, *(JobDir / File)) || Bytes.Num() != Keys * Bones * 10 * int32(sizeof(float))) { Failures.Add(Name + TEXT("：结果文件不完整或原动画已不存在。")); continue; }
		const float* Data = reinterpret_cast<const float*>(Bytes.GetData()); bool bFinite = true;
		for (int32 I = 0; I < Keys * Bones * 10; ++I) { bFinite &= FMath::IsFinite(Data[I]); }
		if (!bFinite) { Failures.Add(Name + TEXT("：结果里有无效数字，没有生成动画。")); continue; }

		FString PackageName, AssetName;
		FreeName(Request->GetStringField(TEXT("output_folder")) / Clip->GetStringField(TEXT("output")), PackageName, AssetName);
		UPackage* Package = CreatePackage(*PackageName); UAnimSequence* Seq = NewObject<UAnimSequence>(Package, *AssetName, RF_Public | RF_Standalone | RF_Transactional);
		Seq->SetSkeleton(Garment->Skeleton); TArray<TArray<FTransform>> Local; Local.SetNum(Keys);
		for (int32 K = 0; K < Keys; ++K)
		{
			Local[K].SetNum(Bones);
			for (int32 B = 0; B < Bones; ++B) { const float* F = Data + (K * Bones + B) * 10; Local[K][B] = FTransform(FQuat(F[0], F[1], F[2], F[3]).GetNormalized(), FVector(F[4], F[5], F[6]), FVector(F[7], F[8], F[9])); }
		}
		for (int32 B = 0; B < Bones; ++B)
		{
			FRawAnimSequenceTrack Track;
			for (int32 K = 0; K < Keys; ++K) { Track.PosKeys.Add(Local[K][B].GetTranslation()); Track.RotKeys.Add(Local[K][B].GetRotation()); Track.ScaleKeys.Add(Local[K][B].GetScale3D()); }
			Seq->AddNewRawTrack(Ref.GetBoneName(B), &Track);
		}
		Seq->SetRawNumberOfFrame(Keys); Seq->SequenceLength = Source->SequenceLength; Seq->RateScale = Source->RateScale;
		Seq->bEnableRootMotion = Source->bEnableRootMotion; Seq->RootMotionRootLock = Source->RootMotionRootLock; Seq->bForceRootLock = Source->bForceRootLock; Seq->SetPreviewMesh(Wear);
		Seq->MarkRawDataAsModified(); Seq->PostProcessSequence();

		// Play the new asset on the garment and compare it with what the solver asked for.
		USkeletalMeshComponent* Comp = MakePoser(Scene, Wear, Seq);
		if (!Comp) { Failures.Add(Name + TEXT("：生成的动画无法在衣服上播放。")); }
		else
		{
			float Cm = 0.f, Deg = 0.f; TArray<FTransform> World; World.SetNum(Bones);
			for (int32 K = 0; K < Keys; ++K)
			{
				Pose(Comp, KeyTime(Seq, K, Keys)); const TArray<FTransform>& Now = Comp->GetComponentSpaceTransforms();
				for (int32 B = 0; B < Bones; ++B)
				{
					const int32 Parent = Ref.GetParentIndex(B); World[B] = Parent < 0 ? Local[K][B] : Local[K][B] * World[Parent];
					if (Parent < 0 && IsRootHeld(Seq))                                                // played in place: check the travel in the track itself, the rest relative to the held root
					{
						const FTransform Root = Seq->ExtractRootTrackTransform(KeyTime(Seq, K, Keys), nullptr);
						Cm = FMath::Max(Cm, FVector::Dist(Root.GetTranslation(), World[B].GetTranslation())); Deg = FMath::Max(Deg, Angle(Root.GetRotation(), World[B].GetRotation()));
						World[B] = Now[B];
					}
					Cm = FMath::Max(Cm, FVector::Dist(World[B].GetTranslation(), Now[B].GetTranslation())); Deg = FMath::Max(Deg, Angle(World[B].GetRotation(), Now[B].GetRotation()));
				}
			}
			Scene.RemoveComponent(Comp); WorstCm = FMath::Max(WorstCm, Cm); WorstDeg = FMath::Max(WorstDeg, Deg);
			UE_LOG(LogVertexClothBake, Display, TEXT("Created %s: %d keys, %d bones, playback differs from the solver by at most %.4f cm / %.4f deg"), *PackageName, Keys, Bones, Cm, Deg);
		}
		FAssetRegistryModule::AssetCreated(Seq); Seq->MarkPackageDirty();
		FVertexClothBakeResult& Result = OutResults.AddDefaulted_GetRef(); Result.Source = Source; Result.Baked = Seq; Result.Garment = Wear; Result.Job = JobDir; Result.Clip = C;
	}
	OutNote = FString::Printf(TEXT("写入核对：播放结果和计算结果最多差 %.3f cm / %.3f 度。"), WorstCm, WorstDeg);
	if (Wear != Garment) { OutNote += TEXT("\n新权重写在衣服副本里：") + Wear->GetPathName(); }
	if (WorstCm > .5f) { OutNote += TEXT("\n注意：差得偏多，可能是衣服骨架的“平移重定向”设置不是 Animation。"); }
	for (const FString& F : Failures) { OutNote += TEXT("\n没有生成 ") + F; }
	if (OutResults.Num() == 0) { OutError = OutNote; return false; }
	return true;
}

bool VertexClothBake::FindCloth(const FVertexClothBakeResult& Result, const FString& LastJob, FString& OutFile, FString& OutError)
{
	const FString Dir = Result.Job.IsEmpty() ? LastJob : Result.Job; TSharedPtr<FJsonObject> Request; OutError = TEXT("找不到这次烘焙的顶点数据，请重新烘焙后再对比。");
	if (Dir.IsEmpty() || !Result.Baked || !Result.Source || !LoadJson(Dir / TEXT("request.json"), Request)) { return false; }
	const auto& Clips = Request->GetArrayField(TEXT("clips")); const auto& Bones = Request->GetObjectField(TEXT("garment"))->GetArrayField(TEXT("bones"));
	for (int32 C = 0; C < Clips.Num(); ++C)
	{
		if (Clips[C]->AsObject()->GetStringField(TEXT("asset")) != Result.Source->GetPathName() || (Result.Clip != INDEX_NONE && Result.Clip != C)) { continue; }
		const int32 Keys = int32(Clips[C]->AsObject()->GetNumberField(TEXT("keys"))), Key = Keys / 2; TArray<uint8> Bytes;
		if (!FFileHelper::LoadFileToArray(Bytes, *(Dir / FString::Printf(TEXT("result_%02d.bin"), C)), FILEREAD_Silent) || Bytes.Num() != Keys * Bones.Num() * 10 * int32(sizeof(float))) { continue; }
		const float* Data = reinterpret_cast<const float*>(Bytes.GetData()) + Key * Bones.Num() * 10; bool bSame = true; int32 Checked = 0;
		for (int32 B = 0; bSame && B < Bones.Num(); ++B)
		{
			const int32 Track = Result.Baked->GetAnimationTrackNames().IndexOfByKey(FName(*Bones[B]->AsObject()->GetStringField(TEXT("name")))); if (Track == INDEX_NONE) { continue; }
			const TArray<FQuat>& Rot = Result.Baked->GetRawAnimationTrack(Track).RotKeys; if (!Rot.Num()) { continue; }
			const float* F = Data + B * 10; bSame = Angle(FQuat(F[0], F[1], F[2], F[3]).GetNormalized(), Rot[FMath::Min(Key, Rot.Num() - 1)]) < .05f; ++Checked;
		}
		if (!bSame || !Checked) { continue; }
		OutFile = Dir / FString::Printf(TEXT("cloth_%02d.bin"), C); return FPaths::FileExists(OutFile);
	}
	return false;
}
