#include "CoreMinimal.h"
#include "Misc/CommandLine.h"
#include "RequiredProgramMainCPPInclude.h"
#include "Trace/Analysis.h"
#include "Trace/Analyzer.h"
#include "Trace/DataStream.h"
#include <cstdio>
#include <share.h>

IMPLEMENT_APPLICATION(QuickBuildTrace, "QuickBuildTrace");

namespace
{
class FStartupTiming : public UE::Trace::IAnalyzer
{
    enum : uint16 { Load, BookmarkSpec, Bookmark };
    struct FThreadLoads { TArray<FString> Stack; double Last = 0; };
    struct FSpan { FString Module; double Start, End; };
    TMap<uint32, FThreadLoads> Threads;
    TArray<FSpan> Spans;
    TSet<uint64> StartupPoints;
    bool bBrokenStack = false;
    double StartupEnd = -1;

    void OnAnalysisBegin(const FOnAnalysisContext& Context) override
    {
        Context.InterfaceBuilder.RouteEvent(Load, "Cpu", "LoadModule", true);
        Context.InterfaceBuilder.RouteEvent(BookmarkSpec, "Misc", "BookmarkSpec");
        Context.InterfaceBuilder.RouteEvent(Bookmark, "Misc", "Bookmark");
    }

    bool OnEvent(uint16 Route, EStyle Style, const FOnEventContext& Context) override
    {
        const auto& Event = Context.EventData;
        if (Route == BookmarkSpec)
        {
            FString Format;
            Event.GetString("FormatString", Format);
            if (Format == TEXT("Editor Startup")) { StartupPoints.Add(Event.GetValue<uint64>("BookmarkPoint")); }
        }
        else if (Route == Bookmark && StartupEnd < 0 && StartupPoints.Contains(Event.GetValue<uint64>("BookmarkPoint")))
        {
            StartupEnd = Context.EventTime.AsSeconds(Event.GetValue<uint64>("Cycle"));
        }
        else if (Route == Load && Context.EventTime.GetTimestamp())
        {
            const double Now = Context.EventTime.AsSeconds();
            FThreadLoads& Thread = Threads.FindOrAdd(Context.ThreadInfo.GetId());
            // 只把两次加载边界之间的时间记到栈顶模块，递归加载的依赖由自己的模块承担。
            if (!Thread.Stack.IsEmpty()) { Spans.Add({Thread.Stack.Last(), Thread.Last, Now}); }
            if (Style == EStyle::EnterScope)
            {
                FString Name;
                Event.GetString("Name", Name);
                Thread.Stack.Add(MoveTemp(Name));
            }
            else if (Style == EStyle::LeaveScope)
            {
                if (Thread.Stack.IsEmpty()) { bBrokenStack = true; }
                else { Thread.Stack.Pop(EAllowShrinking::No); }
            }
            Thread.Last = Now;
        }
        return true;
    }

public:
    bool Print() const
    {
        if (StartupEnd < 0 || bBrokenStack || Spans.IsEmpty()) { return false; }
        TMap<FString, double> Modules;
        for (const FSpan& Span : Spans)
        {
            if (Span.Start < StartupEnd && !Span.Module.IsEmpty())
            {
                Modules.FindOrAdd(Span.Module) += (FMath::Min(StartupEnd, Span.End) - Span.Start) * 1000;
            }
        }
        for (const auto& KV : Threads)
        {
            const FThreadLoads& Thread = KV.Value;
            if (!Thread.Stack.IsEmpty() && Thread.Last < StartupEnd && !Thread.Stack.Last().IsEmpty())
            {
                Modules.FindOrAdd(Thread.Stack.Last()) += (StartupEnd - Thread.Last) * 1000;
            }
        }
        Modules.KeySort([](const FString& A, const FString& B) { return A < B; });
        for (const auto& KV : Modules) { printf("%s\t%.6f\n", TCHAR_TO_UTF8(*KV.Key), KV.Value); }
        return !Modules.IsEmpty();
    }
};

struct FTraceInput : UE::Trace::IInDataStream
{
    FILE* File = nullptr;
    int32 Read(void* Data, uint32 Size) override { return int32(fread(Data, 1, Size, File)); }
};
}

INT32_MAIN_INT32_ARGC_TCHAR_ARGV()
{
    if (ArgC != 2) { return 1; }
    FCommandLine::Set(TEXT(""));
    FTraceInput Input;
    // UE 仍在写入时由调用方显示“正在采集”，下一次读取再发布最终结果。
    Input.File = _wfsopen(ArgV[1], L"rb", _SH_DENYWR);
    if (!Input.File) { return 2; }
    FStartupTiming Timing;
    UE::Trace::FAnalysisContext Analysis;
    Analysis.AddAnalyzer(Timing);
    Analysis.Process(Input).Wait();
    fclose(Input.File);
    return Timing.Print() ? 0 : 3;
}
