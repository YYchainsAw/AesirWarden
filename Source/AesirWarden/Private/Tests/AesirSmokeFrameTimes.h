// Copyright (c) 2026 YYchainsAw. All rights reserved.

#pragma once

#include "CoreMinimal.h"

class FAesirSmokeFrameTimes
{
public:
	struct FSummary
	{
		int32 Frames = 0;
		double AverageFps = 0.0;
		double AverageMs = 0.0;
		double P95Ms = 0.0;
		double MaxMs = 0.0;
	};

	void Reset() { SamplesMs.Reset(); }
	void Add(double DeltaSeconds) { SamplesMs.Add(DeltaSeconds * 1000.0); }

	FSummary Summarize()
	{
		if (SamplesMs.IsEmpty()) { return {}; }

		double TotalMs = 0.0;
		for (const double SampleMs : SamplesMs)
		{
			TotalMs += SampleMs;
		}
		SamplesMs.Sort();
		const int32 Frames = SamplesMs.Num();
		const int32 P95Index = FMath::FloorToInt(0.95 * (Frames - 1));
		return { Frames, TotalMs > 0.0 ? Frames * 1000.0 / TotalMs : 0.0,
			TotalMs / Frames, SamplesMs[P95Index], SamplesMs.Last() };
	}

private:
	TArray<double> SamplesMs;
};
