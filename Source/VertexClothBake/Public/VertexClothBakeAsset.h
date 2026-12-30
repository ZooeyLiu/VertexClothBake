// VertexClothBake - the asset a user fills in, and the buttons that start a bake.
#pragma once

#include "CoreMinimal.h"
#include "Engine/DataAsset.h"
#include "Engine/DeveloperSettings.h"
#include "Engine/EngineTypes.h"
#include "Factories/Factory.h"
#include "VertexClothBakeAsset.generated.h"

class UAnimSequence;
class USkeletalMesh;

UENUM()
enum class EVertexClothPlayback : uint8
{
	Auto UMETA(DisplayName = "自动判断"),
	Loop UMETA(DisplayName = "循环动作"),
	Once UMETA(DisplayName = "单次动作")
};

UENUM()
enum class EVertexClothQuality : uint8
{
	Preview UMETA(DisplayName = "预览（快）"),
	Standard UMETA(DisplayName = "标准"),
	Fine UMETA(DisplayName = "精细（慢）")
};

UENUM()
enum class EVertexClothTrial : uint8
{
	Fast UMETA(DisplayName = "快速（看手感）"),
	Exact UMETA(DisplayName = "准确（看穿插，用“3 布料”的质量）")
};

USTRUCT(BlueprintType)
struct FVertexClothBakeClip
{
	GENERATED_BODY()

	/** 角色动画。只读取，不会修改。 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "动画", meta = (DisplayName = "角色动画"))
	UAnimSequence* Animation = nullptr;

	/** 留空就按“2 输出”的前缀和后缀起名。填了就用这里的完整名字，不加前缀。 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "动画", meta = (DisplayName = "输出名字"))
	FString OutputName;

	/** 自动判断：动画首尾姿势一致就当作循环。 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "动画", meta = (DisplayName = "播放方式"))
	EVertexClothPlayback Playback = EVertexClothPlayback::Auto;
};

/** 衣服上的一个区域，由几条骨骼链组成。所有区域仍在同一次模拟里，互相会碰撞；勾选的参数用这里的值，没勾选的用整件衣服的值。 */
USTRUCT(BlueprintType)
struct FVertexClothBakeRegion
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "区域", meta = (DisplayName = "名字"))
	FString Name;

	/** 点“显示分区”时用的颜色。 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "区域", meta = (DisplayName = "显示颜色", HideAlphaChannel))
	FLinearColor Color = FLinearColor(.5f, .5f, .5f);

	/** 每条骨骼链用它的第一根骨骼表示。在下面的“骨骼链”表里分配。 */
	UPROPERTY(BlueprintReadWrite, Category = "区域")
	TArray<FName> Chains;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "区域", meta = (InlineEditConditionToggle, ScriptName = "UseDensity"))
	bool bDensity = false;

	/** 每平方米布料的重量。 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "区域", meta = (DisplayName = "布料重量 (kg/平方米)", EditCondition = "bDensity", ClampMin = "0.02", ClampMax = "2"))
	float Density = 0.15f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "区域", meta = (InlineEditConditionToggle, ScriptName = "UseStretch"))
	bool bStretch = false;

	/** 越大越不容易被拉长。 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "区域", meta = (DisplayName = "拉伸硬度", EditCondition = "bStretch", ClampMin = "100", ClampMax = "20000"))
	float Stretch = 2000.f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "区域", meta = (InlineEditConditionToggle, ScriptName = "UseBend"))
	bool bBend = false;

	/** 越大越硬挺，越小越柔软。 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "区域", meta = (DisplayName = "弯曲硬度", EditCondition = "bBend", ClampMin = "0", ClampMax = "10"))
	float Bend = 0.05f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "区域", meta = (InlineEditConditionToggle, ScriptName = "UseDamping"))
	bool bDamping = false;

	/** 越大抖动越少、动作越"肉"。 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "区域", meta = (DisplayName = "布料阻尼", EditCondition = "bDamping", ClampMin = "0", ClampMax = "200"))
	float Damping = 40.f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "区域", meta = (InlineEditConditionToggle, ScriptName = "UseDrag"))
	bool bDrag = false;

	/** 越大飘得越慢、停得越快。飘带不勾选时，用整件衣服的 3 倍。 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "区域", meta = (DisplayName = "空气阻力", EditCondition = "bDrag", ClampMin = "0", ClampMax = "60"))
	float Drag = 4.f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "区域", meta = (InlineEditConditionToggle, ScriptName = "UseHold"))
	bool bHold = false;

	/** 半固定的点在松动范围以内被拉回身体的力度。 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "区域", meta = (DisplayName = "牵引强度", EditCondition = "bHold", ClampMin = "0", ClampMax = "2000"))
	float Hold = 50.f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "区域", meta = (InlineEditConditionToggle, ScriptName = "UseSlack"))
	bool bSlack = false;

	/** 一半属于身体的点最多能离开身体多远。0 表示不限制。 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "区域", meta = (DisplayName = "松动范围 (cm)", EditCondition = "bSlack", ClampMin = "0", ClampMax = "30"))
	float Slack = 2.f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "区域", meta = (InlineEditConditionToggle, ScriptName = "UseFixedBelow"))
	bool bFixedBelow = false;

	/** 受衣服骨骼影响的比例低于这个值的点，完全跟着身体走。 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "区域", meta = (DisplayName = "固定程度 %", EditCondition = "bFixedBelow", ClampMin = "1", ClampMax = "95"))
	float FixedBelowPercent = 1.f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "区域", meta = (InlineEditConditionToggle, ScriptName = "UseFirstLoose"))
	bool bFirstLoose = false;

	/** 只对和衣服不相连的布片（例如飘带）有效：每条骨链第一节有多自由。0 是完全跟着身体，100 是完全自由。 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "区域", meta = (DisplayName = "第一节放松 %", EditCondition = "bFirstLoose", ClampMin = "0", ClampMax = "100"))
	float FirstLoose = 40.f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "区域", meta = (InlineEditConditionToggle, ScriptName = "UseSecondLoose"))
	bool bSecondLoose = false;

	/** 只对和衣服不相连的布片（例如飘带）有效：每条骨链第二节有多自由。再往下的都是完全自由。 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "区域", meta = (DisplayName = "第二节放松 %", EditCondition = "bSecondLoose", ClampMin = "0", ClampMax = "100"))
	float SecondLoose = 85.f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "区域", meta = (InlineEditConditionToggle, ScriptName = "UseBoneSmooth"))
	bool bBoneSmooth = false;

	/** 越大这个区域的骨骼动得越平滑，也越不贴合布料。飘带抖就调大。 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "区域", meta = (DisplayName = "骨骼平滑", EditCondition = "bBoneSmooth", ClampMin = "0.05", ClampMax = "20"))
	float BoneSmooth = 1.f;
};

USTRUCT(BlueprintType)
struct FVertexClothBakeResult
{
	GENERATED_BODY()

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "结果", meta = (DisplayName = "角色动画"))
	UAnimSequence* Source = nullptr;

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "结果", meta = (DisplayName = "烘焙出的衣服动画"))
	UAnimSequence* Baked = nullptr;

	/** 这个动画要配哪件衣服。优化过权重时是新生成的副本，用在原来的衣服上效果会差一些。 */
	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "结果", meta = (DisplayName = "配套的衣服网格体"))
	USkeletalMesh* Garment = nullptr;

	/** 来自哪个任务文件夹的第几个动作，用来找到顶点布料。 */
	UPROPERTY()
	FString Job;

	UPROPERTY()
	int32 Clip = INDEX_NONE;
};

/** 布料顶点烘焙：在衣服的顶点上做布料模拟，再反算成衣服骨骼动画。 */
UCLASS(BlueprintType)
class VERTEXCLOTHBAKE_API UVertexClothBakeAsset : public UDataAsset
{
	GENERATED_BODY()

public:
	UVertexClothBakeAsset();

	/** 角色身体，用来带动衣服，也是布料的碰撞体。 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "1 输入", meta = (DisplayName = "角色网格体"))
	USkeletalMesh* CharacterMesh = nullptr;

	/** 衣服网格体。身体骨骼要和角色同名；角色没有的骨骼就是会被烘焙的衣服骨骼。不需要动画蓝图。 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "1 输入", meta = (DisplayName = "衣服网格体"))
	USkeletalMesh* GarmentMesh = nullptr;

	/** 要烘焙的动作，可以填多个，会依次计算。 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "1 输入", meta = (DisplayName = "动画列表", TitleProperty = "Animation"))
	TArray<FVertexClothBakeClip> Clips;

	/** 生成的动画放在哪里。 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "2 输出", meta = (DisplayName = "输出文件夹", ContentDir))
	FDirectoryPath OutputFolder;

	/** 新动画叫“前缀_后缀”，例如 V8_World_Run_1。留空就只用后缀。重名时后面自动加 _bake2、_bake3，不覆盖旧资产。 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "2 输出", meta = (DisplayName = "名字前缀"))
	FString NamePrefix = TEXT("VBaked");

	/** 打勾：后缀就是动画列表里那个动画序列的名字。去掉勾：用下面自己填的后缀。 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "2 输出", meta = (DisplayName = "后缀用动画序列的名字"))
	bool bNameFromAnimation = true;

	/** 一次烘焙几个动画时，后面自动加 _01、_02。 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "2 输出", meta = (DisplayName = "自定义后缀", EditCondition = "!bNameFromAnimation"))
	FString NameSuffix;

	/** 质量越高，每帧算的小步越多，越不容易穿插，也越慢。 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "3 布料", meta = (DisplayName = "质量"))
	EVertexClothQuality Quality = EVertexClothQuality::Standard;

	/** 一个点受衣服骨骼影响的比例低于这个值，就完全跟着身体走，不参与模拟。调高能锁住腰线和袖口，但裙片可能甩得更厉害。默认 1 表示只锁住完全属于身体的点。 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "3 布料", meta = (DisplayName = "固定程度 %", ClampMin = "1", ClampMax = "95"))
	float FixedBelowPercent = 1.f;

	/** 一半属于身体的点最多能离开身体多远。越偏向身体的点越短，完全自由的点不受限。腰线被顶起来就调小；0 表示不限制。 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "3 布料", meta = (DisplayName = "腰线松动范围 (cm)", ClampMin = "0", ClampMax = "30"))
	float Slack = 2.f;

	/** 半固定的点（腰线、袖口）在松动范围以内被拉回身体的力度。 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "3 布料", meta = (DisplayName = "牵引强度", ClampMin = "0", ClampMax = "2000"))
	float Hold = 50.f;

	/** 和衣服不相连的布片（例如飘带）也参与模拟：每条骨链的第一节固定在身体上，往下逐渐放松，尾巴自由。关掉后它们直接跟着身体走。 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "3 布料", meta = (DisplayName = "模拟飘带等独立布片"))
	bool bSimulateFloating = true;

	/** 每平方米布料的重量。 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "3 布料", meta = (DisplayName = "布料重量 (kg/平方米)", ClampMin = "0.02", ClampMax = "2"))
	float Density = 0.15f;

	/** 越大越不容易被拉长。 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "3 布料", meta = (DisplayName = "拉伸硬度", ClampMin = "100", ClampMax = "20000"))
	float Stretch = 2000.f;

	/** 越大越硬挺，越小越柔软。 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "3 布料", meta = (DisplayName = "弯曲硬度", ClampMin = "0", ClampMax = "10"))
	float Bend = 0.05f;

	/** 布料内部消耗晃动的能力。越大抖动越少、动作越"肉"；太小时裙片会乱甩。 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "3 布料", meta = (DisplayName = "布料阻尼", ClampMin = "0", ClampMax = "200"))
	float Damping = 40.f;

	/** 越大飘得越慢、停得越快。 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "3 布料", meta = (DisplayName = "空气阻力", ClampMin = "0", ClampMax = "20"))
	float Drag = 4.f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "3 布料", meta = (DisplayName = "摩擦", ClampMin = "0", ClampMax = "1"))
	float Friction = 0.1f;

	/** 布料和身体、布料和布料之间保持的距离。 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "3 布料", meta = (DisplayName = "碰撞厚度 (cm)", ClampMin = "0.2", ClampMax = "3"))
	float CollisionMargin = 0.8f;

	/** 角色坐标里的气流，厘米/秒。原地跑步的动画想要迎面风时填写，全 0 表示无风。 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "3 布料", meta = (DisplayName = "气流 (cm/s)"))
	FVector AirFlow = FVector::ZeroVector;

	/** 循环动作先跑几圈再取最后一圈。 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "3 布料", meta = (DisplayName = "循环圈数", ClampMin = "2", ClampMax = "20"))
	int32 LoopRounds = 5;

	/** 按骨骼链把衣服分成几个区域，各用各的参数。空着就是整件衣服用同一套参数。 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "3 布料分区", meta = (DisplayName = "区域", TitleProperty = "Name"))
	TArray<FVertexClothBakeRegion> Regions;

	/** 生成一件衣服副本，只改权重，让骨骼能跟上布料，明显减少穿进身体。原来的衣服不会被修改。要共用一件衣服的动作请放进同一次烘焙。 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "4 骨骼反算", meta = (DisplayName = "优化权重（生成衣服副本）"))
	bool bOptimiseWeights = true;

	/** 越大骨骼动得越平滑，也越不贴合布料。 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "4 骨骼反算", meta = (DisplayName = "平滑", ClampMin = "0.05", ClampMax = "20"))
	float BoneSmooth = 1.f;

	/** 反算时衣服和身体保持的距离。 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "4 骨骼反算", meta = (DisplayName = "离身体的距离 (cm)", ClampMin = "0", ClampMax = "3"))
	float Clearance = 0.3f;

	/** 这些衣服骨骼不参与布料，跟着身体走。 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "4 骨骼反算", AdvancedDisplay, meta = (DisplayName = "强制跟随身体的骨骼"))
	TArray<FName> FixedBones;

	/** 角色也有的同名骨骼，但要当作衣服骨骼来算。 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "4 骨骼反算", AdvancedDisplay, meta = (DisplayName = "强制自由的骨骼"))
	TArray<FName> FreeBones;

	/** 试算“动画列表”里的第几个，从 0 开始。 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "0 试算", meta = (DisplayName = "试算第几个动画", ClampMin = "0"))
	int32 TrialClip = 0;

	/** 从第几帧开始。布料从这一帧的姿势静止起步，所以最好比想看的地方早 10～20 帧。 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "0 试算", meta = (DisplayName = "开始帧", ClampMin = "0"))
	int32 TrialStart = 0;

	/** 到第几帧结束。段越短越快，建议 30～90 帧。超过动画长度时算到最后一帧。 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "0 试算", meta = (DisplayName = "结束帧", ClampMin = "2"))
	int32 TrialEnd = 60;

	/** 快速：看布重不重、飘不飘、停得快不快；穿插和打结不准。准确：和烘焙用一样的精度，慢几倍。 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "0 试算", meta = (DisplayName = "精度"))
	EVertexClothTrial TrialQuality = EVertexClothTrial::Fast;

	/** 最近两次算完的试算。 */
	UPROPERTY()
	FString LastTrial;

	UPROPERTY()
	FString OlderTrial;

	UPROPERTY(VisibleAnywhere, Transient, BlueprintReadOnly, Category = "0 状态", meta = (DisplayName = "状态", MultiLine = true))
	FString Status;

	/** 每次烘焙的结果，最新的在最前面。新动画需要你自己保存。 */
	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "5 结果", meta = (DisplayName = "烘焙结果"))
	TArray<FVertexClothBakeResult> Results;

	/** 预览“烘焙结果”里的第几个。 */
	UPROPERTY(EditAnywhere, Category = "5 结果", meta = (DisplayName = "预览第几个", ClampMin = "0"))
	int32 PreviewIndex = 0;

	UPROPERTY()
	FString LastJob;

	UFUNCTION(CallInEditor, Category = "0 状态", meta = (DisplayName = "① 烘焙"))
	void Bake();

	UFUNCTION(CallInEditor, Category = "0 状态", meta = (DisplayName = "② 取消"))
	void Cancel();

	UFUNCTION(CallInEditor, Category = "0 状态", meta = (DisplayName = "③ 打开报告"))
	void OpenReport();

	/** 按现在的设置会生成的名字：动画列表里每个动画一个，最后是配套的衣服（不优化权重时没有）。重名的编号到生成时才加。 */
	UFUNCTION(BlueprintCallable, Category = "VertexClothBake")
	TArray<FString> GetOutputNames() const;

	/** 在关卡原点放一个临时的角色和衣服（镜头自动转到正面），循环播放结果；再点一次移除。不会保存进关卡。 */
	UFUNCTION(BlueprintCallable, Category = "VertexClothBake")
	void TogglePreview();

	/** 只算一小段的布料，不算骨骼，不生成资产。算完在关卡里和上一次试算并排循环播放。 */
	UFUNCTION(BlueprintCallable, Category = "VertexClothBake")
	bool StartTrial(FString& OutError);

	/** 显示最近一次试算（左边是再上一次）；正在显示时关掉。 */
	UFUNCTION(BlueprintCallable, Category = "VertexClothBake")
	void ToggleTrial();

	/** 正在显示试算时：这次和上次改了哪些参数。 */
	UFUNCTION(BlueprintCallable, Category = "VertexClothBake")
	static FString GetTrialText();

	/** 预览控制：面板上的按钮和脚本共用。 */
	UFUNCTION(BlueprintCallable, Category = "VertexClothBake")
	void PreviewPlayPause();

	/** 暂停并前进（正数）或后退（负数）几帧。 */
	UFUNCTION(BlueprintCallable, Category = "VertexClothBake")
	void PreviewStep(int32 Frames);

	/** 换到下一个（1）或上一个（-1）结果，位置、速度和暂停状态不变。 */
	UFUNCTION(BlueprintCallable, Category = "VertexClothBake")
	void PreviewSwitch(int32 Direction);

	/** 在骨骼版旁边同时显示原始的顶点布料；再点一次关掉。 */
	UFUNCTION(BlueprintCallable, Category = "VertexClothBake")
	void PreviewCompare();

	/** 正在对比时：顶点布料和骨骼版这一刻平均差多少厘米。没有对比时为 -1。 */
	UFUNCTION(BlueprintCallable, Category = "VertexClothBake")
	static float GetCompareDistance();

	UFUNCTION(BlueprintCallable, Category = "VertexClothBake")
	static void PreviewSetSpeed(float Speed);

	/** 名字|当前帧|最后一帧|是否在播放|速度；没有预览时为空。 */
	UFUNCTION(BlueprintCallable, Category = "VertexClothBake")
	static FString GetPreviewState();

	/** 按骨骼链自动分成裙子、袖子、飘带等区域。已有的同名区域保留它的参数。 */
	UFUNCTION(BlueprintCallable, Category = "VertexClothBake")
	bool AutoRegions(FString& OutError);

	/** 把一条骨骼链放进第几个区域；-1 表示不分区，用整件衣服的参数。 */
	UFUNCTION(BlueprintCallable, Category = "VertexClothBake")
	void SetChainRegion(FName Chain, int32 Region);

	/** 这条骨骼链在第几个区域；-1 表示没有分。 */
	UFUNCTION(BlueprintCallable, Category = "VertexClothBake")
	int32 GetChainRegion(FName Chain) const;

	/** 衣服上所有的骨骼链：名字|挂在哪根骨骼上|几根骨骼|几个顶点|是否和衣服不相连。 */
	UFUNCTION(BlueprintCallable, Category = "VertexClothBake")
	TArray<FString> GetChains() const;

	/** 在预览位置的右边放一个静止的角色（镜头自动转到正面），衣服按区域上色；再点一次移除。不会保存进关卡，也不需要先烘焙。 */
	UFUNCTION(BlueprintCallable, Category = "VertexClothBake")
	void ToggleRegionView();

	/** 在“显示分区”里把一条骨骼链标成黄色；填 None 取消。 */
	UFUNCTION(BlueprintCallable, Category = "VertexClothBake")
	void HighlightChain(FName Chain);

	/** 计算期间关掉过编辑器时，用它把算完的结果取回来。 */
	UFUNCTION(CallInEditor, Category = "0 状态", meta = (DisplayName = "⑤ 重新载入上次结果"))
	void ImportLast();

	/** 给脚本用：和点“烘焙”一样，但用返回值报告问题。 */
	UFUNCTION(BlueprintCallable, Category = "VertexClothBake")
	bool StartBake(FString& OutError);

	/** 给脚本用：把某个任务文件夹里算完的结果载入进来。 */
	UFUNCTION(BlueprintCallable, Category = "VertexClothBake")
	bool ImportJob(const FString& JobFolder, FString& OutError);

	UFUNCTION(BlueprintCallable, Category = "VertexClothBake")
	static bool IsBaking();

	/** 给没有界面的脚本用：推进一次状态检查。 */
	UFUNCTION(BlueprintCallable, Category = "VertexClothBake")
	static void Pump();

	virtual bool IsEditorOnly() const override { return true; }
	virtual void PostEditChangeProperty(FPropertyChangedEvent& Event) override;
	virtual void PostEditUndo() override;
};

/** 编辑器偏好设置里的本机路径，只影响自己。 */
UCLASS(config = EditorPerProjectUserSettings, meta = (DisplayName = "布料顶点烘焙"))
class VERTEXCLOTHBAKE_API UVertexClothBakeSettings : public UDeveloperSettings
{
	GENERATED_BODY()

public:
	UVertexClothBakeSettings();
	virtual FName GetContainerName() const override { return TEXT("Editor"); }
	virtual FName GetCategoryName() const override { return TEXT("Plugins"); }

	/** 装有 numpy、warp、newton 的 Python。 */
	UPROPERTY(config, EditAnywhere, Category = "路径", meta = (DisplayName = "Python 程序", FilePathFilter = "exe"))
	FFilePath Python;

	/** 中间文件和报告放在哪里。 */
	UPROPERTY(config, EditAnywhere, Category = "路径", meta = (DisplayName = "任务文件夹"))
	FDirectoryPath Jobs;
};

UCLASS()
class UVertexClothBakeFactory : public UFactory
{
	GENERATED_BODY()

public:
	UVertexClothBakeFactory();
	virtual UObject* FactoryCreateNew(UClass* Class, UObject* InParent, FName Name, EObjectFlags Flags, UObject* Context, FFeedbackContext* Warn) override;
	virtual uint32 GetMenuCategories() const override;
	virtual FText GetDisplayName() const override;
	virtual bool ShouldShowInNewMenu() const override { return true; }
};
