// Copyright Epic Games, Inc. All Rights Reserved.

#include "WorldMap/WorldBorderPipeline.h"

#include "HAL/FileManager.h"
#include "HAL/PlatformMemory.h"
#include "HAL/PlatformMisc.h"
#include "Async/ParallelFor.h"
#include "IImageWrapper.h"
#include "IImageWrapperModule.h"
#include "Misc/FileHelper.h"
#include "Misc/DateTime.h"
#include "Misc/Paths.h"
#include "Misc/SecureHash.h"
#include "Modules/ModuleManager.h"
#if WITH_DEV_AUTOMATION_TESTS
#include "Misc/AutomationTest.h"
#endif

#include <algorithm>

namespace WorldBorderPipeline
{
	namespace
	{
		struct FSegment
		{
			uint64 PairKey = 0;
			uint64 NodeA = 0;
			uint64 NodeB = 0;
		};

		struct FHalfEdge
		{
			uint64 PairKey = 0;
			uint64 NodeKey = 0;
			int32 SegmentIndex = INDEX_NONE;
		};

		struct FSmoothedSDFPath
		{
			uint32 RegionA = 0;
			uint32 RegionB = 0;
			TArray<FVector2d> RawPoints;
			TArray<FVector2d> CandidatePoints;
			float SmoothingFraction = 1.0f;
		};

		struct FExactSDFSegment
		{
			double Ax = 0.0, Ay = 0.0, Bx = 0.0, By = 0.0;
			uint32 LocationA = 0;
			uint32 LocationB = 0;
		};

		struct FRuntimeBorderPath
		{
			int32 PathID = 0;
			uint32 LocationA = 0;
			uint32 LocationB = 0;
			int32 PointStart = 0;
			int32 PointCount = 0;
		};

		struct FRuntimeBorderPathCache
		{
			FString SourcePath;
			FDateTime SourceTimestamp;
			int64 SourceSize = -1;
			TArray<FRuntimeBorderPath> Paths;
			TArray<FVector2f> Points;
			TArray<TArray<int32>> PathIDsByLocation;
			TArray<int32> PathIndexByID;
		};

		static FCriticalSection RuntimeBorderPathCacheMutex;
		static TMap<FString, TSharedPtr<const FRuntimeBorderPathCache>> RuntimeBorderPathCaches;

		static TSharedPtr<const FRuntimeBorderPathCache> GetRuntimeBorderPathCache(const FString& CsvPath, FString& OutError,
			double& OutElapsedMs, bool& bOutCacheHit)
		{
			const double StartSeconds = FPlatformTime::Seconds();
			bOutCacheHit = false;
			const FString Key = FPaths::ConvertRelativePathToFull(CsvPath);
			FScopeLock Lock(&RuntimeBorderPathCacheMutex);
			const FDateTime SourceTimestamp = IFileManager::Get().GetTimeStamp(*Key);
			const int64 SourceSize = IFileManager::Get().FileSize(*Key);
			if (const TSharedPtr<const FRuntimeBorderPathCache>* Existing = RuntimeBorderPathCaches.Find(Key))
				if (Existing->IsValid() && (*Existing)->SourceTimestamp == SourceTimestamp && (*Existing)->SourceSize == SourceSize)
				{
					bOutCacheHit = true;
					OutElapsedMs = (FPlatformTime::Seconds() - StartSeconds) * 1000.0;
					return *Existing;
				}

			FString Csv;
			if (!FFileHelper::LoadFileToString(Csv, *Key))
			{
				OutElapsedMs = (FPlatformTime::Seconds() - StartSeconds) * 1000.0;
				OutError = FString::Printf(TEXT("Could not load selected-boundary path cache: %s"), *Key);
				return nullptr;
			}

			TSharedPtr<FRuntimeBorderPathCache> Cache = MakeShared<FRuntimeBorderPathCache>();
			Cache->SourcePath = Key;
			Cache->SourceTimestamp = SourceTimestamp;
			Cache->SourceSize = SourceSize;
			const TCHAR* Cursor = *Csv;
			while (*Cursor && *Cursor != TEXT('\n')) ++Cursor;
			if (*Cursor == TEXT('\n')) ++Cursor;
			auto ReadField = [&Cursor](double& OutValue)
			{
				while (*Cursor == TEXT(' ') || *Cursor == TEXT('\t')) ++Cursor;
				if (!*Cursor || *Cursor == TEXT('\n') || *Cursor == TEXT('\r')) return false;
				OutValue = FCString::Atod(Cursor);
				while (*Cursor && *Cursor != TEXT(',') && *Cursor != TEXT('\n') && *Cursor != TEXT('\r')) ++Cursor;
				if (*Cursor == TEXT(',')) ++Cursor;
				return true;
			};

			int32 CurrentPathID = INDEX_NONE;
			FRuntimeBorderPath CurrentPath;
			auto FlushPath = [&]()
			{
				if (CurrentPathID != INDEX_NONE && CurrentPath.LocationA > 0 && CurrentPath.LocationB > 0 && CurrentPath.PointCount >= 2)
					Cache->Paths.Add(CurrentPath);
				CurrentPath = FRuntimeBorderPath();
			};
			while (*Cursor)
			{
				while (*Cursor == TEXT('\r') || *Cursor == TEXT('\n')) ++Cursor;
				if (!*Cursor) break;
				double Fields[6] = {};
				bool bValidRow = true;
				for (double& Field : Fields) if (!ReadField(Field)) { bValidRow = false; break; }
				if (!bValidRow)
				{
					while (*Cursor && *Cursor != TEXT('\n')) ++Cursor;
					continue;
				}
				const int32 PathID = FMath::RoundToInt(Fields[0]);
				const uint32 LocationA = static_cast<uint32>(FMath::Max(0.0, Fields[1]));
				const uint32 LocationB = static_cast<uint32>(FMath::Max(0.0, Fields[2]));
				if (PathID != CurrentPathID)
				{
					FlushPath();
					CurrentPathID = PathID;
					CurrentPath.PathID = PathID;
					CurrentPath.LocationA = LocationA;
					CurrentPath.LocationB = LocationB;
					CurrentPath.PointStart = Cache->Points.Num();
				}
				if (CurrentPath.LocationA > 0 && CurrentPath.LocationB > 0)
				{
					Cache->Points.Emplace(static_cast<float>(Fields[4]), static_cast<float>(Fields[5]));
					++CurrentPath.PointCount;
				}
				while (*Cursor && *Cursor != TEXT('\n')) ++Cursor;
			}
			FlushPath();
			if (Cache->Paths.IsEmpty())
			{
				OutElapsedMs = (FPlatformTime::Seconds() - StartSeconds) * 1000.0;
				OutError = FString::Printf(TEXT("No valid shared border paths found in %s"), *Key);
				return nullptr;
			}
			int32 MaxLocationID = 0;
			for (const FRuntimeBorderPath& Path : Cache->Paths)
				MaxLocationID = FMath::Max(MaxLocationID, static_cast<int32>(FMath::Max(Path.LocationA, Path.LocationB)));
			Cache->PathIDsByLocation.SetNum(MaxLocationID + 1);
			int32 MaxPathID = 0;
			for (int32 PathIndex = 0; PathIndex < Cache->Paths.Num(); ++PathIndex)
				MaxPathID = FMath::Max(MaxPathID, Cache->Paths[PathIndex].PathID);
			Cache->PathIndexByID.Init(INDEX_NONE, MaxPathID + 1);
			for (const FRuntimeBorderPath& Path : Cache->Paths)
			{
				if (Cache->PathIndexByID.IsValidIndex(Path.PathID))
					Cache->PathIndexByID[Path.PathID] = static_cast<int32>(&Path - Cache->Paths.GetData());
				if (Cache->PathIDsByLocation.IsValidIndex(Path.LocationA)) Cache->PathIDsByLocation[Path.LocationA].Add(Path.PathID);
				if (Path.LocationB != Path.LocationA && Cache->PathIDsByLocation.IsValidIndex(Path.LocationB))
					Cache->PathIDsByLocation[Path.LocationB].Add(Path.PathID);
			}
			TSharedPtr<const FRuntimeBorderPathCache> ImmutableCache = Cache;
			RuntimeBorderPathCaches.Add(Key, ImmutableCache);
			OutElapsedMs = (FPlatformTime::Seconds() - StartSeconds) * 1000.0;
			UE_LOG(LogTemp, Display, TEXT("Selected SDF path cache built: %d land-border paths, %d control points, %.2f MB source, %.1f ms."),
				Cache->Paths.Num(), Cache->Points.Num(), static_cast<double>(SourceSize) / (1024.0 * 1024.0), OutElapsedMs);
			return ImmutableCache;
		}

		struct FSourceTopologyCache
		{
			TArray<uint64> PixelCountsById;
			TSet<uint64> AdjacencyPairs;
			TMap<int32, uint32> AnchorIdByPixel;
			TArray<uint8> AnchorPresenceBits;
			uint64 ConnectedComponentCount = 0;
			uint32 MaxId = 0;
			uint32 UniqueNonzeroIds = 0;
			bool bInitialized = false;
		};

		static uint64 MakeNodeKey(const int32 X2, const int32 Y2)
		{
			return (static_cast<uint64>(static_cast<uint32>(Y2)) << 32) | static_cast<uint32>(X2);
		}

		static FVector2d NodeToOutput(const uint64 NodeKey, const int32 GridWidth, const int32 GridHeight, const int32 OutputWidth, const int32 OutputHeight)
		{
			const int32 X2 = static_cast<int32>(NodeKey & 0xffffffffu);
			const int32 Y2 = static_cast<int32>(NodeKey >> 32);
			const double GX = static_cast<double>(X2) * 0.5;
			const double GY = static_cast<double>(Y2) * 0.5;
			return FVector2d(
				GX * (OutputWidth - 1) / FMath::Max(1, GridWidth - 1),
				GY * (OutputHeight - 1) / FMath::Max(1, GridHeight - 1));
		}

		static void SmoothPath(TArray<FVector2d>& Points, const int32 Iterations)
		{
			for (int32 Iteration = 0; Iteration < Iterations && Points.Num() > 2; ++Iteration)
			{
				// Keep these as spline control points. Chaikin corner cutting used to
				// multiply the point count by 2^iterations, creating a 150+ MB CSV
				// and making the eventual ribbon mesh needlessly enormous.
				TArray<FVector2d> Smoothed = Points;
				for (int32 Index = 1; Index + 1 < Points.Num(); ++Index)
				{
					Smoothed[Index] = Points[Index] * 0.5 + (Points[Index - 1] + Points[Index + 1]) * 0.25;
				}
				Points = MoveTemp(Smoothed);
			}
		}

		static FVector2d CatmullRom(const FVector2d& P0, const FVector2d& P1, const FVector2d& P2, const FVector2d& P3, const double T)
		{
			const double T2 = T * T;
			const double T3 = T2 * T;
			return (P1 * 2.0 + (P2 - P0) * T + (P0 * 2.0 - P1 * 5.0 + P2 * 4.0 - P3) * T2 + (-P0 + P1 * 3.0 - P2 * 3.0 + P3) * T3) * 0.5;
		}

		static float PathNoise1D(const double Distance, const double Wavelength, const uint64 PairKey, const uint32 Salt)
		{
			const double Position = Distance / Wavelength;
			const int64 Cell = FMath::FloorToInt64(Position);
			const float T = FMath::SmoothStep(0.0f, 1.0f, static_cast<float>(Position - Cell));
			auto HashValue = [PairKey, Salt](const int64 Index)
			{
				uint32 H = static_cast<uint32>(PairKey) ^ static_cast<uint32>(PairKey >> 32) ^ static_cast<uint32>(Index) * 0x9e3779b9u ^ Salt;
				H ^= H >> 16; H *= 0x7feb352du; H ^= H >> 15; H *= 0x846ca68bu; H ^= H >> 16;
				return static_cast<float>(H & 0xffffu) / 32767.5f - 1.0f;
			};
			return FMath::Lerp(HashValue(Cell), HashValue(Cell + 1), T);
		}

		static void AddNaturalWaviness(TArray<FVector2d>& Points, const uint64 PairKey, const float Waviness)
		{
			if (Points.Num() < 4 || Waviness <= 0.0f) return;
			TArray<double> Distances;
			Distances.SetNumZeroed(Points.Num());
			for (int32 Index = 1; Index < Points.Num(); ++Index)
				Distances[Index] = Distances[Index - 1] + FVector2d::Distance(Points[Index - 1], Points[Index]);
			const double TotalLength = Distances.Last();
			if (TotalLength < 6.0) return;
			const double EndFade = FMath::Min(10.0, TotalLength * 0.2);
			const TArray<FVector2d> Original = Points;
			for (int32 Index = 1; Index + 1 < Original.Num(); ++Index)
			{
				const FVector2d Tangent = (Original[Index + 1] - Original[Index - 1]).GetSafeNormal();
				if (Tangent.IsNearlyZero()) continue;
				const FVector2d Normal(-Tangent.Y, Tangent.X);
				const double Distance = Distances[Index];
				const float FadeIn = FMath::SmoothStep(0.0f, 1.0f, static_cast<float>(Distance / EndFade));
				const float FadeOut = FMath::SmoothStep(0.0f, 1.0f, static_cast<float>((TotalLength - Distance) / EndFade));
				const float Fade = FMath::Min(FadeIn, FadeOut);
				const float Wave = PathNoise1D(Distance, 36.0, PairKey, 0x41a7u) * 3.2f
					+ PathNoise1D(Distance, 13.0, PairKey, 0x8c31u) * 1.35f
					+ PathNoise1D(Distance, 4.5, PairKey, 0xe2b9u) * 0.45f;
				const float LocalSpacing = static_cast<float>(FMath::Min(
					FVector2d::Distance(Original[Index - 1], Original[Index]),
					FVector2d::Distance(Original[Index + 1], Original[Index])));
				const float MaxOffset = FMath::Min(8.0f, LocalSpacing * 0.22f) * Waviness;
				Points[Index] = Original[Index] + Normal * (FMath::Clamp(Wave * Waviness, -MaxOffset, MaxOffset) * Fade);
			}
		}

		static double PointSegmentDistanceSquared(const FVector2d& Point, const FVector2d& A, const FVector2d& B)
		{
			const FVector2d AB = B - A;
			const double LengthSquared = AB.SizeSquared();
			const double T = LengthSquared > 1.0e-12 ? FMath::Clamp(FVector2d::DotProduct(Point - A, AB) / LengthSquared, 0.0, 1.0) : 0.0;
			return (Point - (A + AB * T)).SizeSquared();
		}

		static TArray<FVector2d> SimplifyOpenPath(const TArray<FVector2d>& Points, const double TolerancePixels)
		{
			if (Points.Num() <= 2) return Points;
			TArray<uint8> Keep;
			Keep.Init(0, Points.Num());
			Keep[0] = Keep.Last() = 1;
			TArray<FIntPoint> Stack;
			Stack.Reserve(128);
			Stack.Add(FIntPoint(0, Points.Num() - 1));
			const double ToleranceSquared = TolerancePixels * TolerancePixels;
			while (!Stack.IsEmpty())
			{
				const FIntPoint Range = Stack.Pop(EAllowShrinking::No);
				const FVector2d& A = Points[Range.X];
				const FVector2d& B = Points[Range.Y];
				double MaxDistance = ToleranceSquared;
				int32 MaxIndex = INDEX_NONE;
				for (int32 Index = Range.X + 1; Index < Range.Y; ++Index)
				{
					const double Distance = PointSegmentDistanceSquared(Points[Index], A, B);
					if (Distance > MaxDistance) { MaxDistance = Distance; MaxIndex = Index; }
				}
				if (MaxIndex != INDEX_NONE)
				{
					Keep[MaxIndex] = 1;
					Stack.Add(FIntPoint(Range.X, MaxIndex));
					Stack.Add(FIntPoint(MaxIndex, Range.Y));
				}
			}
			TArray<FVector2d> Result;
			for (int32 Index = 0; Index < Points.Num(); ++Index) if (Keep[Index]) Result.Add(Points[Index]);
			return Result;
		}

		static TArray<FVector2d> SimplifyPath(const TArray<FVector2d>& Points, const double TolerancePixels)
		{
			if (Points.Num() < 4 || !Points[0].Equals(Points.Last(), 1.0e-6)) return SimplifyOpenPath(Points, TolerancePixels);
			TArray<FVector2d> Ring = Points;
			Ring.Pop(EAllowShrinking::No);
			if (Ring.Num() < 3) return Points;
			int32 SplitIndex = 1;
			for (int32 Index = 2; Index < Ring.Num(); ++Index)
				if (FVector2d::Distance(Ring[0], Ring[Index]) > FVector2d::Distance(Ring[0], Ring[SplitIndex])) SplitIndex = Index;
			TArray<FVector2d> FirstArc, SecondArc;
			for (int32 Index = 0; Index <= SplitIndex; ++Index) FirstArc.Add(Ring[Index]);
			for (int32 Index = SplitIndex; Index < Ring.Num(); ++Index) SecondArc.Add(Ring[Index]);
			SecondArc.Add(Ring[0]);
			TArray<FVector2d> A = SimplifyOpenPath(FirstArc, TolerancePixels);
			TArray<FVector2d> B = SimplifyOpenPath(SecondArc, TolerancePixels);
			A.Pop(EAllowShrinking::No);
			A.Append(B);
			return A;
		}

		static void RasterizeSegment(TArray<uint8>& Mask, const int32 Width, const int32 Height, const FVector2d& A, const FVector2d& B, const float Radius)
		{
			const double MinX = FMath::Min(A.X, B.X) - Radius - 1.0;
			const double MaxX = FMath::Max(A.X, B.X) + Radius + 1.0;
			const double MinY = FMath::Min(A.Y, B.Y) - Radius - 1.0;
			const double MaxY = FMath::Max(A.Y, B.Y) + Radius + 1.0;
			const int32 X0 = FMath::Clamp(FMath::FloorToInt(MinX), 0, Width - 1);
			const int32 X1 = FMath::Clamp(FMath::CeilToInt(MaxX), 0, Width - 1);
			const int32 Y0 = FMath::Clamp(FMath::FloorToInt(MinY), 0, Height - 1);
			const int32 Y1 = FMath::Clamp(FMath::CeilToInt(MaxY), 0, Height - 1);
			const FVector2d AB = B - A;
			const double LengthSquared = FMath::Max(1.0e-8, AB.SizeSquared());
			for (int32 Y = Y0; Y <= Y1; ++Y)
			{
				for (int32 X = X0; X <= X1; ++X)
				{
					const FVector2d P(X + 0.5, Y + 0.5);
					const double T = FMath::Clamp(FVector2d::DotProduct(P - A, AB) / LengthSquared, 0.0, 1.0);
					const double Distance = (P - (A + AB * T)).Size();
					const double Coverage = 1.0 - FMath::SmoothStep(static_cast<double>(Radius) - 0.5, static_cast<double>(Radius) + 0.5, Distance);
					const int32 Index = Y * Width + X;
					Mask[Index] = FMath::Max(Mask[Index], static_cast<uint8>(FMath::Clamp(FMath::RoundToInt(Coverage * 255.0), 0, 255)));
				}
			}
		}

		static void RasterizeSpline(TArray<uint8>& Mask, const int32 Width, const int32 Height, const TArray<FVector2d>& Points, const float Radius)
		{
			if (Points.Num() < 2) return;
			for (int32 Index = 0; Index + 1 < Points.Num(); ++Index)
			{
				const FVector2d& P1 = Points[Index];
				const FVector2d& P2 = Points[Index + 1];
				const FVector2d& P0 = Points[Index > 0 ? Index - 1 : Index];
				const FVector2d& P3 = Points[Index + 2 < Points.Num() ? Index + 2 : Index + 1];
				const double Chord = FVector2d::Distance(P1, P2);
				const int32 Steps = FMath::Clamp(FMath::CeilToInt(Chord * 1.5), 2, 64);
				FVector2d Previous = P1;
				for (int32 Step = 1; Step <= Steps; ++Step)
				{
					const FVector2d Current = CatmullRom(P0, P1, P2, P3, static_cast<double>(Step) / Steps);
					RasterizeSegment(Mask, Width, Height, Previous, Current, Radius);
					Previous = Current;
				}
			}
		}

		static double Cross2D(const FVector2d& A, const FVector2d& B)
		{
			return A.X * B.Y - A.Y * B.X;
		}

		static bool SegmentsIntersect(const FVector2d& A, const FVector2d& B, const FVector2d& C, const FVector2d& D)
		{
			const FVector2d R = B - A;
			const FVector2d S = D - C;
			const double Denominator = Cross2D(R, S);
			const FVector2d CA = C - A;
			if (FMath::Abs(Denominator) < 1.0e-10)
			{
				if (FMath::Abs(Cross2D(CA, R)) >= 1.0e-10) return false;
				const double LengthSquared = R.SizeSquared();
				if (LengthSquared < 1.0e-12) return (A - C).SizeSquared() < 1.0e-10;
				const double T0 = FVector2d::DotProduct(CA, R) / LengthSquared;
				const double T1 = T0 + FVector2d::DotProduct(S, R) / LengthSquared;
				return FMath::Max(FMath::Min(T0, T1), 0.0) <= FMath::Min(FMath::Max(T0, T1), 1.0) + 1.0e-10;
			}
			const double T = Cross2D(CA, S) / Denominator;
			const double U = Cross2D(CA, R) / Denominator;
			return T >= -1.0e-10 && T <= 1.0 + 1.0e-10 && U >= -1.0e-10 && U <= 1.0 + 1.0e-10;
		}

		static void MarkBoundaryAdjacencies(TArray<uint8>& EdgeBits, const int32 Width, const int32 Height,
			const FVector2d& A, const FVector2d& B)
		{
			const int32 MinX = FMath::FloorToInt(FMath::Min(A.X, B.X)) - 1;
			const int32 MaxX = FMath::CeilToInt(FMath::Max(A.X, B.X)) + 1;
			const int32 MinY = FMath::FloorToInt(FMath::Min(A.Y, B.Y)) - 1;
			const int32 MaxY = FMath::CeilToInt(FMath::Max(A.Y, B.Y)) + 1;
			for (int32 Y = FMath::Max(0, MinY); Y <= FMath::Min(Height - 1, MaxY); ++Y)
			{
				for (int32 X = FMath::Max(0, MinX); X <= FMath::Min(Width - 2, MaxX); ++X)
				{
					if (SegmentsIntersect(A, B, FVector2d(X, Y), FVector2d(X + 1, Y)))
						EdgeBits[Y * Width + X] |= 0x01;
				}
			}
			for (int32 Y = FMath::Max(0, MinY); Y <= FMath::Min(Height - 2, MaxY); ++Y)
			{
				for (int32 X = FMath::Max(0, MinX); X <= FMath::Min(Width - 1, MaxX); ++X)
				{
					if (SegmentsIntersect(A, B, FVector2d(X, Y), FVector2d(X, Y + 1)))
						EdgeBits[Y * Width + X] |= 0x02;
				}
			}
		}

		static void RasterizeSplineAdjacencyBarriers(TArray<uint8>& EdgeBits, const int32 Width, const int32 Height,
			const TArray<FVector2d>& Points)
		{
			if (Points.Num() < 2) return;
			for (int32 Index = 0; Index + 1 < Points.Num(); ++Index)
			{
				const FVector2d& P1 = Points[Index];
				const FVector2d& P2 = Points[Index + 1];
				const FVector2d& P0 = Points[Index > 0 ? Index - 1 : Index];
				const FVector2d& P3 = Points[Index + 2 < Points.Num() ? Index + 2 : Index + 1];
				const int32 Steps = FMath::Clamp(FMath::CeilToInt(FVector2d::Distance(P1, P2) * 1.5), 2, 64);
				FVector2d Previous = P1;
				for (int32 Step = 1; Step <= Steps; ++Step)
				{
					const FVector2d Current = CatmullRom(P0, P1, P2, P3, static_cast<double>(Step) / Steps);
					MarkBoundaryAdjacencies(EdgeBits, Width, Height, Previous, Current);
					Previous = Current;
				}
			}
		}

		static uint32 SampleLocationId(const TArray<uint32>& SourceIds, const int32 Width, const int32 Height,
			const FVector2d& GridPosition)
		{
			const int32 X = FMath::Clamp(FMath::RoundToInt(GridPosition.X), 0, Width - 1);
			const int32 Y = FMath::Clamp(FMath::RoundToInt(GridPosition.Y), 0, Height - 1);
			return SourceIds[Y * Width + X];
		}

		static float MeasureInsideClearance(const TArray<uint32>& SourceIds, const int32 Width, const int32 Height,
			const FVector2d& BoundaryPoint, const FVector2d& Direction, const uint32 SideId)
		{
			if (SideId == 0) return 0.0f;
			float Clearance = 0.0f;
			for (float Distance = 1.0f; Distance <= 24.0f; Distance += 1.0f)
			{
				if (SampleLocationId(SourceIds, Width, Height, BoundaryPoint + Direction * Distance) != SideId) break;
				Clearance = Distance;
			}
			return Clearance;
		}

		/** Reduce only the normal motion that consumes the locally narrower side of a shared SDF boundary. */
		static void ProtectNarrowSideFromSplineMotion(TArray<FVector2d>& CandidatePoints, const TArray<FVector2d>& RawPoints,
			const TArray<uint32>& SourceIds, const TArray<uint64>& SourceAreaById, const uint32 RegionA, const uint32 RegionB,
			const int32 GridWidth, const int32 GridHeight, const int32 OutputWidth, const int32 OutputHeight)
		{
			if (CandidatePoints.Num() < 3 || CandidatePoints.Num() != RawPoints.Num()) return;
			const double ToGridX = static_cast<double>(FMath::Max(1, GridWidth - 1)) / FMath::Max(1, OutputWidth - 1);
			const double ToGridY = static_cast<double>(FMath::Max(1, GridHeight - 1)) / FMath::Max(1, OutputHeight - 1);
			const uint64 AreaA = SourceAreaById.IsValidIndex(static_cast<int32>(RegionA)) ? SourceAreaById[RegionA] : 0;
			const uint64 AreaB = SourceAreaById.IsValidIndex(static_cast<int32>(RegionB)) ? SourceAreaById[RegionB] : 0;
			if (!AreaA || !AreaB) return;
			const double GlobalProtection = FMath::Clamp(FMath::Sqrt(
				static_cast<double>(FMath::Min(AreaA, AreaB)) / FMath::Max(AreaA, AreaB)), 0.20, 1.0);

			for (int32 Index = 1; Index + 1 < CandidatePoints.Num(); ++Index)
			{
				const FVector2d RawGrid(RawPoints[Index].X * ToGridX, RawPoints[Index].Y * ToGridY);
				const FVector2d CandidateGrid(CandidatePoints[Index].X * ToGridX, CandidatePoints[Index].Y * ToGridY);
				const FVector2d Tangent((RawPoints[Index + 1].X - RawPoints[Index - 1].X) * ToGridX,
					(RawPoints[Index + 1].Y - RawPoints[Index - 1].Y) * ToGridY);
				const FVector2d UnitTangent = Tangent.GetSafeNormal();
				if (UnitTangent.IsNearlyZero()) continue;
				const FVector2d Normal(-UnitTangent.Y, UnitTangent.X);
				const uint32 PositiveId = SampleLocationId(SourceIds, GridWidth, GridHeight, RawGrid + Normal * 1.5);
				const uint32 NegativeId = SampleLocationId(SourceIds, GridWidth, GridHeight, RawGrid - Normal * 1.5);
				if (!((PositiveId == RegionA && NegativeId == RegionB) || (PositiveId == RegionB && NegativeId == RegionA))) continue;

				const FVector2d Motion = CandidateGrid - RawGrid;
				const double SignedNormalMotion = FVector2d::DotProduct(Motion, Normal);
				if (FMath::Abs(SignedNormalMotion) < 1.0e-4) continue;

				// Motion toward +Normal consumes the negative side; motion toward -Normal consumes the positive side.
				const uint32 ConsumedSideId = SignedNormalMotion > 0.0 ? NegativeId : PositiveId;
				const uint32 ExpandedSideId = SignedNormalMotion > 0.0 ? PositiveId : NegativeId;
				const FVector2d ConsumedDirection = SignedNormalMotion > 0.0 ? -Normal : Normal;
				const FVector2d ExpandedDirection = -ConsumedDirection;
				const float ConsumedClearance = MeasureInsideClearance(SourceIds, GridWidth, GridHeight, RawGrid, ConsumedDirection, ConsumedSideId);
				const float ExpandedClearance = MeasureInsideClearance(SourceIds, GridWidth, GridHeight, RawGrid, ExpandedDirection, ExpandedSideId);
				if (ConsumedClearance >= ExpandedClearance || ExpandedClearance < 1.0f) continue;

				const double LocalProtection = FMath::Clamp(static_cast<double>(ConsumedClearance) / ExpandedClearance, 0.15, 1.0);
				const double KeepFraction = FMath::Clamp(FMath::Sqrt(LocalProtection) * GlobalProtection, 0.15, 1.0);
				const double RemovedNormalMotion = SignedNormalMotion * (1.0 - KeepFraction);
				const FVector2d CorrectedGrid = CandidateGrid - Normal * RemovedNormalMotion;
				CandidatePoints[Index] = FVector2d(CorrectedGrid.X / ToGridX, CorrectedGrid.Y / ToGridY);
			}
		}

		static bool BuildSmoothedLocationIds(const TArray<uint32>& SourceIds, const TArray<uint8>& EdgeBits,
			const int32 Width, const int32 Height, TArray<uint32>& OutSmoothedIds, FString& OutReport,
			FString& OutStatisticsCsv, FString& OutAdjacencyCsv, TSet<uint32>& OutProblemIds,
			bool& OutCanBeCanonical)
		{
			OutProblemIds.Reset();
			OutCanBeCanonical = false;
			const int32 PixelCount = Width * Height;
			if (Width < 2 || Height < 2 || SourceIds.Num() != PixelCount || EdgeBits.Num() != PixelCount) return false;
			uint32 MaxId = 0;
			for (const uint32 Id : SourceIds) MaxId = FMath::Max(MaxId, Id);
			TArray<uint64> SourceCounts;
			SourceCounts.SetNumZeroed(static_cast<int32>(MaxId) + 1);
			TSet<uint64> SourceAdjacency;
			for (int32 Y = 0; Y < Height; ++Y)
			{
				for (int32 X = 0; X < Width; ++X)
				{
					const int32 Index = Y * Width + X;
					const uint32 Id = SourceIds[Index];
					++SourceCounts[Id];
					auto AddAdjacency = [&SourceAdjacency](const uint32 A, const uint32 B)
					{
						if (A == B) return;
						SourceAdjacency.Add((static_cast<uint64>(FMath::Min(A, B)) << 32) | FMath::Max(A, B));
					};
					if (X + 1 < Width) AddAdjacency(Id, SourceIds[Index + 1]);
					if (Y + 1 < Height) AddAdjacency(Id, SourceIds[Index + Width]);
				}
			}

			TArray<uint8> Visited;
			Visited.SetNumZeroed((PixelCount + 7) / 8);
			auto IsVisited = [&Visited](const int32 Index) { return (Visited[Index >> 3] & (1u << (Index & 7))) != 0; };
			auto MarkVisited = [&Visited](const int32 Index) { Visited[Index >> 3] |= static_cast<uint8>(1u << (Index & 7)); };
			TArray<int32> Queue;
			Queue.Reserve(4096);
			// Interior anchors use the distance to the nearest source boundary. Each
			// connected source component gets one deterministic maximum-clearance pixel.
			TArray<uint16> SourceBoundaryDistance;
			SourceBoundaryDistance.Init(MAX_uint16, PixelCount);
			for (int32 Y = 0; Y < Height; ++Y)
			{
				for (int32 X = 0; X < Width; ++X)
				{
					const int32 Index = Y * Width + X;
					const uint32 Id = SourceIds[Index];
					if (Id == 0) continue;
					const bool bBoundary = X == 0 || X + 1 == Width || Y == 0 || Y + 1 == Height
						|| SourceIds[Index - 1] != Id || SourceIds[Index + 1] != Id
						|| SourceIds[Index - Width] != Id || SourceIds[Index + Width] != Id;
					if (bBoundary)
					{
						SourceBoundaryDistance[Index] = 0;
						Queue.Add(Index);
					}
				}
			}
		for (int32 Head = 0; Head < Queue.Num(); ++Head)
			{
				const int32 Index = Queue[Head];
				const uint16 NextDistance = static_cast<uint16>(FMath::Min<uint32>(SourceBoundaryDistance[Index] + 1u, MAX_uint16 - 1u));
				const uint32 Id = SourceIds[Index];
				auto TryDistanceVisit = [&](const int32 Neighbor)
				{
					if (SourceIds[Neighbor] != Id || SourceBoundaryDistance[Neighbor] != MAX_uint16) return;
					SourceBoundaryDistance[Neighbor] = NextDistance;
					Queue.Add(Neighbor);
				};
				const int32 X = Index % Width;
				const int32 Y = Index / Width;
				if (X > 0) TryDistanceVisit(Index - 1);
				if (X + 1 < Width) TryDistanceVisit(Index + 1);
				if (Y > 0) TryDistanceVisit(Index - Width);
				if (Y + 1 < Height) TryDistanceVisit(Index + Width);
			}
			TMap<int32, uint32> SourceAnchorByIndex;
			TArray<uint8> SourceAnchorMask;
			SourceAnchorMask.SetNumZeroed((PixelCount + 7) / 8);
			uint64 SourceComponentCount = 0;
			for (int32 Start = 0; Start < PixelCount; ++Start)
			{
				const uint32 Id = SourceIds[Start];
				if (Id == 0 || IsVisited(Start)) continue;
				++SourceComponentCount;
				Queue.Reset();
				Queue.Add(Start);
				MarkVisited(Start);
				double SumX = 0.0, SumY = 0.0;
				uint16 MaxClearance = 0;
				for (int32 Head = 0; Head < Queue.Num(); ++Head)
				{
					const int32 Index = Queue[Head];
					const int32 X = Index % Width, Y = Index / Width;
					SumX += X;
					SumY += Y;
					MaxClearance = FMath::Max(MaxClearance, SourceBoundaryDistance[Index]);
					auto TryComponentVisit = [&](const int32 Neighbor)
					{
						if (SourceIds[Neighbor] != Id || IsVisited(Neighbor)) return;
						MarkVisited(Neighbor);
						Queue.Add(Neighbor);
					};
					if (X > 0) TryComponentVisit(Index - 1);
					if (X + 1 < Width) TryComponentVisit(Index + 1);
					if (Y > 0) TryComponentVisit(Index - Width);
					if (Y + 1 < Height) TryComponentVisit(Index + Width);
				}
				const FVector2d CenterOfMass(SumX / Queue.Num(), SumY / Queue.Num());
				int32 AnchorIndex = Queue[0];
				double BestCenterDistance = TNumericLimits<double>::Max();
				for (const int32 Index : Queue)
				{
					if (SourceBoundaryDistance[Index] != MaxClearance) continue;
					const FVector2d Pixel(Index % Width, Index / Width);
					const double CenterDistance = FVector2d::DistSquared(Pixel, CenterOfMass);
					if (CenterDistance < BestCenterDistance || (CenterDistance == BestCenterDistance && Index < AnchorIndex))
					{
						BestCenterDistance = CenterDistance;
						AnchorIndex = Index;
					}
				}
				SourceAnchorByIndex.Add(AnchorIndex, Id);
				SourceAnchorMask[AnchorIndex >> 3] |= static_cast<uint8>(1u << (AnchorIndex & 7));
			}
			// Reuse the source-component visitation bitset for output-region flooding.
			FMemory::Memzero(Visited.GetData(), Visited.Num());
			OutSmoothedIds.SetNumZeroed(PixelCount);
			TArray<int32> HistogramCount;
			TArray<int32> HistogramStamp;
			HistogramCount.SetNumZeroed(static_cast<int32>(MaxId) + 1);
			HistogramStamp.SetNumZeroed(static_cast<int32>(MaxId) + 1);
			TArray<uint32> TouchedIds;
			TArray<uint32> OutputComponentCounts;
			OutputComponentCounts.SetNumZeroed(static_cast<int32>(MaxId) + 1);
			uint64 ComponentCount = 0;
			uint64 UnanchoredOutputComponents = 0;
			uint64 ConflictingAnchorComponents = 0;
			for (int32 Start = 0; Start < PixelCount; ++Start)
			{
				if (!SourceIds[Start] || IsVisited(Start)) continue;
				Queue.Reset();
				TouchedIds.Reset();
				const int32 ComponentStamp = static_cast<int32>(++ComponentCount);
				Queue.Add(Start);
				MarkVisited(Start);
				uint32 DominantId = MAX_uint32;
				int32 DominantCount = -1;
				uint32 AnchorId = 0;
				uint32 AnchorCount = 0;
				for (int32 Head = 0; Head < Queue.Num(); ++Head)
				{
					const int32 Index = Queue[Head];
					if ((SourceAnchorMask[Index >> 3] & (1u << (Index & 7))) != 0)
					{
						if (const uint32* SeedId = SourceAnchorByIndex.Find(Index))
						{
							AnchorId = *SeedId;
							++AnchorCount;
						}
					}
					const uint32 Id = SourceIds[Index];
					if (HistogramStamp[Id] != ComponentStamp)
					{
						HistogramStamp[Id] = ComponentStamp;
						HistogramCount[Id] = 0;
						TouchedIds.Add(Id);
					}
					const int32 Votes = ++HistogramCount[Id];
					if (Votes > DominantCount || (Votes == DominantCount && Id < DominantId)) { DominantId = Id; DominantCount = Votes; }
					const int32 X = Index % Width;
					const int32 Y = Index / Width;
					auto TryVisit = [&](const int32 Neighbor, const bool bBlocked)
					{
						if (bBlocked || SourceIds[Neighbor] == 0 || IsVisited(Neighbor)) return;
						MarkVisited(Neighbor);
						Queue.Add(Neighbor);
					};
					if (X + 1 < Width) TryVisit(Index + 1, (EdgeBits[Index] & 0x01) != 0);
					if (X > 0) TryVisit(Index - 1, (EdgeBits[Index - 1] & 0x01) != 0);
					if (Y + 1 < Height) TryVisit(Index + Width, (EdgeBits[Index] & 0x02) != 0);
					if (Y > 0) TryVisit(Index - Width, (EdgeBits[Index - Width] & 0x02) != 0);
				}
				const uint32 AssignedId = AnchorCount == 1 ? AnchorId : DominantId;
				if (AnchorCount == 0) ++UnanchoredOutputComponents;
				else if (AnchorCount > 1) ++ConflictingAnchorComponents;
				if (AnchorCount != 1)
				{
					for (const uint32 TouchedId : TouchedIds) if (TouchedId != 0) OutProblemIds.Add(TouchedId);
					if (AnchorId != 0) OutProblemIds.Add(AnchorId);
				}
				++OutputComponentCounts[AssignedId];
				for (const int32 Index : Queue) OutSmoothedIds[Index] = AssignedId;
			}

			TArray<uint64> SmoothedCounts;
			SmoothedCounts.SetNumZeroed(static_cast<int32>(MaxId) + 1);
			TSet<uint64> SmoothedAdjacency;
			uint64 LandWaterMaskMismatchPixels = 0;
			for (int32 Y = 0; Y < Height; ++Y)
			{
				for (int32 X = 0; X < Width; ++X)
				{
					const int32 Index = Y * Width + X;
					const uint32 Id = OutSmoothedIds[Index];
					++SmoothedCounts[Id];
					if ((SourceIds[Index] == 0) != (Id == 0)) ++LandWaterMaskMismatchPixels;
					auto AddAdjacency = [&SmoothedAdjacency](const uint32 A, const uint32 B)
					{
						if (A == B) return;
						SmoothedAdjacency.Add((static_cast<uint64>(FMath::Min(A, B)) << 32) | FMath::Max(A, B));
					};
					if (X + 1 < Width) AddAdjacency(Id, OutSmoothedIds[Index + 1]);
					if (Y + 1 < Height) AddAdjacency(Id, OutSmoothedIds[Index + Width]);
				}
			}
			uint32 LostIds = 0;
			uint32 UniqueSourceIds = 0;
			uint64 AddedAdjacency = 0, RemovedAdjacency = 0;
			OutAdjacencyCsv = TEXT("Change,ID_A,ID_B\n");
			for (uint32 Id = 1; Id <= MaxId; ++Id)
			{
				if (SourceCounts[Id] > 0) ++UniqueSourceIds;
				if (SourceCounts[Id] > 0 && SmoothedCounts[Id] == 0) ++LostIds;
			}
			for (const uint64 Pair : SmoothedAdjacency)
			{
				if (!SourceAdjacency.Contains(Pair))
				{
					++AddedAdjacency;
					const uint32 A = static_cast<uint32>(Pair >> 32), B = static_cast<uint32>(Pair);
					if (A != 0) OutProblemIds.Add(A);
					if (B != 0) OutProblemIds.Add(B);
					OutAdjacencyCsv += FString::Printf(TEXT("Added,%u,%u\n"), A, B);
				}
			}
			for (const uint64 Pair : SourceAdjacency)
			{
				if (!SmoothedAdjacency.Contains(Pair))
				{
					++RemovedAdjacency;
					const uint32 A = static_cast<uint32>(Pair >> 32), B = static_cast<uint32>(Pair);
					if (A != 0) OutProblemIds.Add(A);
					if (B != 0) OutProblemIds.Add(B);
					OutAdjacencyCsv += FString::Printf(TEXT("Removed,%u,%u\n"), A, B);
				}
			}
			const bool bTopologyValid = LostIds == 0 && AddedAdjacency == 0 && RemovedAdjacency == 0
				&& UnanchoredOutputComponents == 0 && ConflictingAnchorComponents == 0;
			OutCanBeCanonical = LostIds == 0 && LandWaterMaskMismatchPixels == 0;
			OutStatisticsCsv = TEXT("ID,SourcePixels,SmoothedPixels,PixelDelta,SmoothedComponents\n");
			for (uint32 Id = 1; Id <= MaxId; ++Id)
			{
				if (SourceCounts[Id] == 0) continue;
				OutStatisticsCsv += FString::Printf(TEXT("%u,%llu,%llu,%lld,%u\n"), Id, SourceCounts[Id], SmoothedCounts[Id],
					static_cast<int64>(SmoothedCounts[Id]) - static_cast<int64>(SourceCounts[Id]), OutputComponentCounts[Id]);
			}
			OutReport = FString::Printf(TEXT("Resolution: %d x %d\nUnique nonzero source IDs: %d\nSource connected components / interior anchors: %llu\nFlood-fill output components: %llu\nUnanchored output components: %llu\nOutput components with multiple anchors: %llu\nLost source IDs: %u\nLand/water mask mismatch pixels: %llu\nAdded adjacency pairs: %llu\nRemoved adjacency pairs: %llu\nTopology validation: %s\nCanonical map eligibility: %s\nAnchor rule: maximum source-boundary clearance; ties resolved toward component center of mass\nAssignment: one source-component anchor per output region; conflicting/unanchored preview regions fall back to source-pixel majority\n"),
				Width, Height, UniqueSourceIds, SourceComponentCount, ComponentCount, UnanchoredOutputComponents,
				ConflictingAnchorComponents, LostIds, LandWaterMaskMismatchPixels, AddedAdjacency, RemovedAdjacency,
				bTopologyValid ? TEXT("PASS") : TEXT("FAIL"), OutCanBeCanonical ? TEXT("YES") : TEXT("NO"));
		return bTopologyValid;
		}

		static void RasterizePolyline(TArray<uint8>& Mask, const int32 Width, const int32 Height, const TArray<FVector2d>& Points, const float Radius)
		{
			for (int32 Index = 0; Index + 1 < Points.Num(); ++Index)
				RasterizeSegment(Mask, Width, Height, Points[Index], Points[Index + 1], Radius);
		}

		static bool SaveMask(const FString& Path, const TArray<uint8>& Mask, const int32 Width, const int32 Height, FString& OutError)
		{
			IImageWrapperModule& Module = FModuleManager::LoadModuleChecked<IImageWrapperModule>(TEXT("ImageWrapper"));
			TSharedPtr<IImageWrapper> Wrapper = Module.CreateImageWrapper(EImageFormat::PNG);
			if (!Wrapper.IsValid() || !Wrapper->SetRaw(Mask.GetData(), Mask.Num(), Width, Height, ERGBFormat::Gray, 8))
			{
				OutError = TEXT("Could not encode the grayscale border texture.");
				return false;
			}
			const TArray64<uint8> Compressed = Wrapper->GetCompressed(100);
			IFileManager::Get().MakeDirectory(*FPaths::GetPath(Path), true);
			if (!FFileHelper::SaveArrayToFile(Compressed, *Path))
			{
				OutError = FString::Printf(TEXT("Could not save border mask: %s"), *Path);
				return false;
			}
			return true;
		}

		static bool SaveSDF16(const FString& Path, const TArray<uint16>& Values, const int32 Width, const int32 Height, FString& OutError)
		{
			IImageWrapperModule& Module = FModuleManager::LoadModuleChecked<IImageWrapperModule>(TEXT("ImageWrapper"));
			TSharedPtr<IImageWrapper> Wrapper = Module.CreateImageWrapper(EImageFormat::PNG);
			const int64 NumBytes = static_cast<int64>(Values.Num()) * sizeof(uint16);
			if (!Wrapper.IsValid() || !Wrapper->SetRaw(reinterpret_cast<const uint8*>(Values.GetData()), NumBytes, Width, Height, ERGBFormat::Gray, 16))
			{
				OutError = TEXT("Could not encode the 16-bit grayscale boundary SDF PNG.");
				return false;
			}
			const TArray64<uint8> Compressed = Wrapper->GetCompressed(100);
			IFileManager::Get().MakeDirectory(*FPaths::GetPath(Path), true);
			if (!FFileHelper::SaveArrayToFile(Compressed, *Path))
			{
				OutError = FString::Printf(TEXT("Could not save 16-bit boundary SDF: %s"), *Path);
				return false;
			}
			return true;
		}

		static bool SaveAdjacentIdsRGBA8(const FString& Path, const TArray<uint8>& Pixels, const int32 Width, const int32 Height, FString& OutError)
		{
			IImageWrapperModule& Module = FModuleManager::LoadModuleChecked<IImageWrapperModule>(TEXT("ImageWrapper"));
			TSharedPtr<IImageWrapper> Wrapper = Module.CreateImageWrapper(EImageFormat::PNG);
			const int64 ExpectedBytes = static_cast<int64>(Width) * Height * 4;
			if (!Wrapper.IsValid() || Pixels.Num() != ExpectedBytes || !Wrapper->SetRaw(Pixels.GetData(), ExpectedBytes, Width, Height, ERGBFormat::RGBA, 8))
			{
				OutError = TEXT("Could not encode the RGBA8 adjacent-location ID map.");
				return false;
			}
			const TArray64<uint8> Compressed = Wrapper->GetCompressed(100);
			IFileManager::Get().MakeDirectory(*FPaths::GetPath(Path), true);
			if (!FFileHelper::SaveArrayToFile(Compressed, *Path))
			{
				OutError = FString::Printf(TEXT("Could not save adjacent-location ID map: %s"), *Path);
				return false;
			}
			return true;
		}

		static void DistanceTransform1D(const float* Input, const int32 Length, float* Output,
			TArray<int32>& Envelope, TArray<double>& Intersections)
		{
			constexpr float Infinity = 1.0e20f;
			int32 FirstFinite = INDEX_NONE;
			for (int32 Index = 0; Index < Length; ++Index)
				if (Input[Index] < Infinity * 0.5f) { FirstFinite = Index; break; }
			if (FirstFinite == INDEX_NONE)
			{
				for (int32 Index = 0; Index < Length; ++Index) Output[Index] = Infinity;
				return;
			}

			int32 K = 0;
			Envelope[0] = FirstFinite;
			Intersections[0] = -TNumericLimits<double>::Max();
			Intersections[1] = TNumericLimits<double>::Max();
			for (int32 Q = FirstFinite + 1; Q < Length; ++Q)
			{
				if (Input[Q] >= Infinity * 0.5f) continue;
				double Split = 0.0;
				for (;;)
				{
					const int32 V = Envelope[K];
					Split = ((static_cast<double>(Input[Q]) + static_cast<double>(Q) * Q) -
						(static_cast<double>(Input[V]) + static_cast<double>(V) * V)) / (2.0 * (Q - V));
					if (Split > Intersections[K] || K == 0) break;
					--K;
				}
				++K;
				Envelope[K] = Q;
				Intersections[K] = Split;
				Intersections[K + 1] = TNumericLimits<double>::Max();
			}

			K = 0;
			for (int32 Q = 0; Q < Length; ++Q)
			{
				while (Intersections[K + 1] < Q) ++K;
				const float Delta = static_cast<float>(Q - Envelope[K]);
				Output[Q] = Delta * Delta + Input[Envelope[K]];
			}
		}

		struct FIndexedCurveSegment
		{
			double Ax = 0.0;
			double Ay = 0.0;
			double Bx = 0.0;
			double By = 0.0;
		};

		struct FUniformCurveSpatialIndex
		{
			static constexpr int32 CellSize = 16;
			int32 Width = 0;
			int32 Height = 0;
			int32 CellsX = 0;
			int32 CellsY = 0;
			TArray<FIndexedCurveSegment> Segments;
			TArray<FIntPoint> LocationPairs;
			TArray<TArray<int32>> Cells;

			bool Build(const TArray<FExactSDFSegment>& InSegments, const int32 InWidth, const int32 InHeight,
				const uint64 AdditionalWorkingBytes, FString& OutError)
			{
				Width = InWidth;
				Height = InHeight;
				CellsX = FMath::DivideAndRoundUp(Width, CellSize);
				CellsY = FMath::DivideAndRoundUp(Height, CellSize);
				const int64 CellCount = static_cast<int64>(CellsX) * CellsY;
				if (InSegments.IsEmpty() || InSegments.Num() > MAX_int32 || CellCount > MAX_int32)
				{
					OutError = TEXT("Exact curve-distance spatial index has no segments or exceeds supported dimensions.");
					return false;
				}

				Segments.SetNumUninitialized(InSegments.Num());
				TArray<int32> ReferenceCounts;
				ReferenceCounts.SetNumZeroed(static_cast<int32>(CellCount));
				int64 TotalReferences = 0;
				auto GetCellRange = [this](const FExactSDFSegment& Segment, int32& X0, int32& X1, int32& Y0, int32& Y1)
				{
					X0 = FMath::Clamp(FMath::FloorToInt(FMath::Min(Segment.Ax, Segment.Bx) / CellSize), 0, CellsX - 1);
					X1 = FMath::Clamp(FMath::FloorToInt(FMath::Max(Segment.Ax, Segment.Bx) / CellSize), 0, CellsX - 1);
					Y0 = FMath::Clamp(FMath::FloorToInt(FMath::Min(Segment.Ay, Segment.By) / CellSize), 0, CellsY - 1);
					Y1 = FMath::Clamp(FMath::FloorToInt(FMath::Max(Segment.Ay, Segment.By) / CellSize), 0, CellsY - 1);
				};
				for (int32 SegmentIndex = 0; SegmentIndex < InSegments.Num(); ++SegmentIndex)
				{
					const FExactSDFSegment& Segment = InSegments[SegmentIndex];
					Segments[SegmentIndex] = { Segment.Ax, Segment.Ay, Segment.Bx, Segment.By };
					int32 X0, X1, Y0, Y1;
					GetCellRange(Segment, X0, X1, Y0, Y1);
					for (int32 Y = Y0; Y <= Y1; ++Y)
					{
						for (int32 X = X0; X <= X1; ++X)
						{
							++ReferenceCounts[Y * CellsX + X];
							++TotalReferences;
						}
					}
				}

				const uint64 EstimatedBytes = static_cast<uint64>(CellCount) * sizeof(TArray<int32>)
					+ static_cast<uint64>(TotalReferences) * sizeof(int32)
					+ static_cast<uint64>(Segments.Num()) * sizeof(FIndexedCurveSegment)
					+ static_cast<uint64>(InSegments.Num()) * sizeof(FIntPoint)
					+ static_cast<uint64>(ReferenceCounts.GetAllocatedSize());
				const uint64 AvailableBytes = FPlatformMemory::GetStats().AvailablePhysical;
				const uint64 RequiredBytes = EstimatedBytes + AdditionalWorkingBytes + 128ull * 1024ull * 1024ull;
				if (AvailableBytes > 0 && AvailableBytes < RequiredBytes)
				{
					OutError = FString::Printf(TEXT("Not enough available memory for exact SDF spatial index: need about %llu MiB plus working memory."),
						(RequiredBytes + 1024ull * 1024ull - 1) / (1024ull * 1024ull));
					return false;
				}

				Cells.SetNum(static_cast<int32>(CellCount));
				LocationPairs.SetNumUninitialized(InSegments.Num());
				for (int32 SegmentIndex = 0; SegmentIndex < InSegments.Num(); ++SegmentIndex)
					LocationPairs[SegmentIndex] = FIntPoint(static_cast<int32>(InSegments[SegmentIndex].LocationA), static_cast<int32>(InSegments[SegmentIndex].LocationB));
				for (int32 CellIndex = 0; CellIndex < Cells.Num(); ++CellIndex)
					if (ReferenceCounts[CellIndex] > 0) Cells[CellIndex].Reserve(ReferenceCounts[CellIndex]);
				for (int32 SegmentIndex = 0; SegmentIndex < InSegments.Num(); ++SegmentIndex)
				{
					int32 X0, X1, Y0, Y1;
					GetCellRange(InSegments[SegmentIndex], X0, X1, Y0, Y1);
					for (int32 Y = Y0; Y <= Y1; ++Y)
						for (int32 X = X0; X <= X1; ++X)
							Cells[Y * CellsX + X].Add(SegmentIndex);
				}
				return true;
			}

			double DistanceSquaredToSegment(const FVector2d& Point, const FIndexedCurveSegment& Segment) const
			{
				const double MidX = (Segment.Ax + Segment.Bx) * 0.5;
				const double ShiftX = FMath::RoundToDouble((Point.X - MidX) / Width) * Width;
				const FVector2d A(Segment.Ax + ShiftX, Segment.Ay);
				const FVector2d B(Segment.Bx + ShiftX, Segment.By);
				return PointSegmentDistanceSquared(Point, A, B);
			}

			double NearestDistanceSquared(const FVector2d& Point, const double MaxDistance, int32* OutNearestSegmentIndex = nullptr) const
			{
				const double MaxDistanceSquared = MaxDistance * MaxDistance;
				const int32 CenterX = FMath::Clamp(FMath::FloorToInt(Point.X / CellSize), 0, CellsX - 1);
				const int32 CenterY = FMath::Clamp(FMath::FloorToInt(Point.Y / CellSize), 0, CellsY - 1);
				const int32 MaxRing = FMath::CeilToInt(MaxDistance / CellSize) + 1;
				double BestSquared = MaxDistanceSquared;
				int32 BestSegmentIndex = INDEX_NONE;
				auto VisitCell = [&](const int32 RawX, const int32 Y)
				{
					if (Y < 0 || Y >= CellsY) return;
					const int32 X = (RawX % CellsX + CellsX) % CellsX;
					const TArray<int32>& Candidates = Cells[Y * CellsX + X];
					for (const int32 SegmentIndex : Candidates)
					{
						const double DistanceSquared = DistanceSquaredToSegment(Point, Segments[SegmentIndex]);
						if (DistanceSquared < BestSquared)
						{
							BestSquared = DistanceSquared;
							BestSegmentIndex = SegmentIndex;
						}
					}
				};

				for (int32 Ring = 0; Ring <= MaxRing; ++Ring)
				{
					const int32 LeftX = CenterX - Ring;
					const int32 RightX = CenterX + Ring;
					const int32 TopY = CenterY - Ring;
					const int32 BottomY = CenterY + Ring;
					if (Ring == 0)
					{
						VisitCell(CenterX, CenterY);
					}
					else
					{
						for (int32 Y = TopY; Y <= BottomY; ++Y)
						{
							VisitCell(LeftX, Y);
							VisitCell(RightX, Y);
						}
						for (int32 X = LeftX + 1; X < RightX; ++X)
						{
							VisitCell(X, TopY);
							VisitCell(X, BottomY);
						}
					}

					const bool bAllXVisited = 2 * Ring + 1 >= CellsX;
					const bool bAllYVisited = TopY <= 0 && BottomY >= CellsY - 1;
				double UnvisitedLowerBound = TNumericLimits<double>::Max();
					if (!bAllXVisited)
					{
						const double LeftBoundary = static_cast<double>(CenterX - Ring) * CellSize;
						const double RightBoundary = static_cast<double>(CenterX + Ring + 1) * CellSize;
						UnvisitedLowerBound = FMath::Min(UnvisitedLowerBound,
							FMath::Min(Point.X - LeftBoundary, RightBoundary - Point.X));
					}
					if (!bAllYVisited)
					{
						if (TopY > 0) UnvisitedLowerBound = FMath::Min(UnvisitedLowerBound, Point.Y - static_cast<double>(TopY) * CellSize);
						if (BottomY < CellsY - 1) UnvisitedLowerBound = FMath::Min(UnvisitedLowerBound,
							FMath::Min(static_cast<double>(BottomY + 1) * CellSize, static_cast<double>(Height)) - Point.Y);
					}
					if (BestSquared <= UnvisitedLowerBound * UnvisitedLowerBound) break;
					if (UnvisitedLowerBound > MaxDistance) break;
				}
				if (OutNearestSegmentIndex) *OutNearestSegmentIndex = BestSegmentIndex;
				return BestSquared;
			}
		};

		static void AppendSplineSegments(TArray<FExactSDFSegment>& OutSegments, const TArray<FVector2d>& Points,
			const uint32 LocationA, const uint32 LocationB)
		{
			if (Points.Num() < 2) return;
			constexpr double MaxCurveErrorPx = 0.125;
			constexpr double MaxCurveErrorSquared = MaxCurveErrorPx * MaxCurveErrorPx;
			for (int32 Index = 0; Index + 1 < Points.Num(); ++Index)
			{
				const FVector2d& P1 = Points[Index];
				const FVector2d& P2 = Points[Index + 1];
				const FVector2d& P0 = Points[Index > 0 ? Index - 1 : Index];
				const FVector2d& P3 = Points[Index + 2 < Points.Num() ? Index + 2 : Index + 1];
				// Uniform Catmull-Rom converted to its equivalent cubic Bezier controls.
				const FVector2d B0 = P1;
				const FVector2d B1 = P1 + (P2 - P0) / 6.0;
				const FVector2d B2 = P2 - (P3 - P1) / 6.0;
				const FVector2d B3 = P2;
				auto Subdivide = [&](auto&& Self, const FVector2d& C0, const FVector2d& C1,
					const FVector2d& C2, const FVector2d& C3, const int32 Depth) -> void
				{
					const double ErrorSquared = FMath::Max(
						PointSegmentDistanceSquared(C1, C0, C3),
						PointSegmentDistanceSquared(C2, C0, C3));
					if (Depth >= 12 || ErrorSquared <= MaxCurveErrorSquared)
					{
						OutSegments.Add({ C0.X, C0.Y, C3.X, C3.Y, LocationA, LocationB });
						return;
					}
					const FVector2d A0 = (C0 + C1) * 0.5;
					const FVector2d A1 = (C1 + C2) * 0.5;
					const FVector2d A2 = (C2 + C3) * 0.5;
					const FVector2d M0 = (A0 + A1) * 0.5;
					const FVector2d M1 = (A1 + A2) * 0.5;
					const FVector2d Mid = (M0 + M1) * 0.5;
					Self(Self, C0, A0, M0, Mid, Depth + 1);
					Self(Self, Mid, M1, A2, C3, Depth + 1);
				};
				Subdivide(Subdivide, B0, B1, B2, B3, 0);
			}
		}

		struct FRuntimeStateBorderGeometry
		{
			TArray<FIntPoint> SegmentRangeByPathID; // X=start, Y=count
			TArray<FExactSDFSegment> Segments;
		};

		static FCriticalSection RuntimeStateBorderGeometryMutex;
		static TMap<FString, TSharedPtr<const FRuntimeStateBorderGeometry>> RuntimeStateBorderGeometryCache;

		static TSharedPtr<const FRuntimeStateBorderGeometry> GetRuntimeStateBorderGeometry(
			const FString& CsvPath, const TSharedPtr<const FRuntimeBorderPathCache>& PathCache, FString& OutError,
			double& OutElapsedMs, bool& bOutCacheHit)
		{
			const double StartedAt = FPlatformTime::Seconds();
			bOutCacheHit = false;
			const FString FullPath = FPaths::ConvertRelativePathToFull(CsvPath);
			const FString Key = FString::Printf(TEXT("%s|%lld|%s"), *FullPath,
				static_cast<long long>(IFileManager::Get().FileSize(*FullPath)),
				*IFileManager::Get().GetTimeStamp(*FullPath).ToString());
			FScopeLock Lock(&RuntimeStateBorderGeometryMutex);
			if (const TSharedPtr<const FRuntimeStateBorderGeometry>* Existing = RuntimeStateBorderGeometryCache.Find(Key))
			{
				bOutCacheHit = true;
				OutElapsedMs = (FPlatformTime::Seconds() - StartedAt) * 1000.0;
				return *Existing;
			}

			TSharedPtr<FRuntimeStateBorderGeometry> Geometry = MakeShared<FRuntimeStateBorderGeometry>();
			Geometry->SegmentRangeByPathID.Init(FIntPoint(0, 0), PathCache->PathIndexByID.Num());
			TArray<FVector2d> PathPoints;
			for (const FRuntimeBorderPath& Path : PathCache->Paths)
			{
				if (Path.LocationA == 0 || Path.LocationB == 0 || Path.PointCount < 2 ||
					!Geometry->SegmentRangeByPathID.IsValidIndex(Path.PathID)) continue;
				const int32 Start = Geometry->Segments.Num();
				PathPoints.Reset();
				PathPoints.Reserve(Path.PointCount);
				for (int32 PointIndex = 0; PointIndex < Path.PointCount; ++PointIndex)
				{
					const FVector2f& Point = PathCache->Points[Path.PointStart + PointIndex];
					PathPoints.Emplace(static_cast<double>(Point.X) * 8191.0, static_cast<double>(Point.Y) * 4095.0);
				}
				AppendSplineSegments(Geometry->Segments, PathPoints, Path.LocationA, Path.LocationB);
				Geometry->SegmentRangeByPathID[Path.PathID] = FIntPoint(Start, Geometry->Segments.Num() - Start);
			}
			if (Geometry->Segments.IsEmpty())
			{
				OutError = TEXT("Could not cache location-border curves for runtime state SDF updates.");
				OutElapsedMs = (FPlatformTime::Seconds() - StartedAt) * 1000.0;
				return nullptr;
			}
			TSharedPtr<const FRuntimeStateBorderGeometry> ImmutableGeometry = Geometry;
			RuntimeStateBorderGeometryCache.Add(Key, ImmutableGeometry);
			OutElapsedMs = (FPlatformTime::Seconds() - StartedAt) * 1000.0;
			UE_LOG(LogTemp, Display, TEXT("Runtime state-SDF geometry cache built: %d exact curve segments, %.1f ms."),
				Geometry->Segments.Num(), OutElapsedMs);
			return ImmutableGeometry;
		}

		static bool BuildLocationBorderSDF(const TArray<uint32>& RegionIds, const int32 GridWidth, const int32 GridHeight,
			const FString& SDFPath, const FLocationBoundarySDFSettings& Settings, FString& OutError,
			const TArray<uint8>* SupersampledPathMask = nullptr, const int32 PathMaskScale = 1,
			const TCHAR* ArtifactPrefix = TEXT("LocationBoundarySDF"), const TCHAR* GeometryDescription = nullptr,
			const TArray<FExactSDFSegment>* ExactCurveSegments = nullptr, const bool bWriteNeighborLocationMap = false)
		{
			const double StartSeconds = FPlatformTime::Seconds();
			const int64 PixelCount64 = static_cast<int64>(GridWidth) * GridHeight;
			if (GridWidth < 2 || GridHeight < 2 || PixelCount64 != RegionIds.Num() || PixelCount64 > MAX_int32)
			{
				OutError = TEXT("Invalid or unsupported ID raster dimensions for SDF generation.");
				return false;
			}
			const float MaxDistancePx = FMath::Clamp(Settings.MaxDistancePx, 1.0f, 512.0f);
			const int32 TileSize = FMath::Clamp(Settings.TileSize, 256, 4096);
			const int32 FieldScale = SupersampledPathMask ? FMath::Clamp(PathMaskScale, 1, 2) : 1;
			const int32 FieldWidth = GridWidth * FieldScale;
			const int32 FieldHeight = GridHeight * FieldScale;
			if (SupersampledPathMask && SupersampledPathMask->Num() != static_cast<int64>(FieldWidth) * FieldHeight)
			{
				OutError = TEXT("The smoothed-path SDF seed mask has invalid dimensions.");
				return false;
			}
			const int32 Halo = FMath::CeilToInt(MaxDistancePx) + FMath::Max(2, Settings.HaloExtraPx);
			const int32 FieldHalo = Halo * FieldScale;
			const FString OutputDirectory = FPaths::GetPath(SDFPath);
			const FString Prefix = ArtifactPrefix ? ArtifactPrefix : TEXT("LocationBoundarySDF");
			const FString GeometryName = GeometryDescription ? GeometryDescription :
				(SupersampledPathMask ? TEXT("smoothed spline paths") : TEXT("4-connected ID raster"));
			const FString StatsPath = FPaths::Combine(OutputDirectory, Prefix + TEXT("_id_statistics.csv"));
			const FString PairsPath = FPaths::Combine(OutputDirectory, Prefix + TEXT("_adjacency_pairs.csv"));
			const FString ReportPath = FPaths::Combine(OutputDirectory, Prefix + TEXT("_audit_report.txt"));
			const FString MetadataPath = FPaths::Combine(OutputDirectory, Prefix + TEXT("_metadata.json"));

			// Exact integer audit and adjacency extraction; never infer IDs from filtered colors.
			TMap<uint32, uint64> PixelCounts;
			TSet<uint64> AdjacencyPairs;
			PixelCounts.Reserve(65536);
			AdjacencyPairs.Reserve(FMath::Max(1024, GridWidth * GridHeight / 80));
			uint64 HorizontalTransitionsAll = 0, VerticalTransitionsAll = 0;
			uint64 HorizontalTransitionsNonZero = 0, VerticalTransitionsNonZero = 0;
			uint32 MinID = MAX_uint32, MaxID = 0;
			auto AddPair = [&AdjacencyPairs](const uint32 A, const uint32 B)
			{
				if (A == B) return;
				const uint32 Low = FMath::Min(A, B), High = FMath::Max(A, B);
				AdjacencyPairs.Add((static_cast<uint64>(Low) << 32) | High);
			};
			for (int32 Y = 0; Y < GridHeight; ++Y)
			{
				for (int32 X = 0; X < GridWidth; ++X)
				{
					const uint32 Id = RegionIds[Y * GridWidth + X];
					++PixelCounts.FindOrAdd(Id);
					MinID = FMath::Min(MinID, Id); MaxID = FMath::Max(MaxID, Id);
					if (X + 1 < GridWidth)
					{
						const uint32 Other = RegionIds[Y * GridWidth + X + 1];
						if (Id != Other) { ++HorizontalTransitionsAll; AddPair(Id, Other); if (Id && Other) ++HorizontalTransitionsNonZero; }
					}
					if (Y + 1 < GridHeight)
					{
						const uint32 Other = RegionIds[(Y + 1) * GridWidth + X];
						if (Id != Other) { ++VerticalTransitionsAll; AddPair(Id, Other); if (Id && Other) ++VerticalTransitionsNonZero; }
					}
				}
				const uint32 First = RegionIds[Y * GridWidth];
				const uint32 Last = RegionIds[Y * GridWidth + GridWidth - 1];
				if (First != Last) { ++HorizontalTransitionsAll; AddPair(First, Last); if (First && Last) ++HorizontalTransitionsNonZero; }
			}
			const uint64 TotalPixels = static_cast<uint64>(PixelCount64);
			const FString IdBufferSHA1 = FSHA1::HashBuffer(RegionIds.GetData(), static_cast<uint64>(RegionIds.Num()) * sizeof(uint32)).ToString();
			const uint64 OutputBufferBytes = TotalPixels * sizeof(uint16);
			const uint64 TotalOutputBufferBytes = OutputBufferBytes * (bWriteNeighborLocationMap ? 3ull : 1ull);
			const uint64 MaxTileEdge = static_cast<uint64>(TileSize) * FieldScale + 2ull * FieldHalo;
			const uint64 TileScratchBytes = MaxTileEdge * MaxTileEdge * sizeof(float) + MaxTileEdge * 32ull;
			const uint64 PathMaskBytes = SupersampledPathMask ? static_cast<uint64>(SupersampledPathMask->Num()) : 0ull;
			const uint64 EstimatedPeakBytes = TotalOutputBufferBytes + OutputBufferBytes + TileScratchBytes + PathMaskBytes + 64ull * 1024ull * 1024ull;
			const uint64 AvailablePhysicalBytes = FPlatformMemory::GetStats().AvailablePhysical;
			uint64 DiskTotalBytes = 0, DiskFreeBytes = 0;
			const bool bDiskStatsAvailable = FPlatformMisc::GetDiskTotalAndFreeSpace(OutputDirectory, DiskTotalBytes, DiskFreeBytes);
			const uint64 ZeroPixels = PixelCounts.FindRef(0);
			TArray<uint32> SortedIds;
			PixelCounts.GetKeys(SortedIds);
			SortedIds.Sort();
			FString StatsCsv = TEXT("ID,PixelCount\n");
			uint64 TinyRegions = 0;
			for (uint32 Id : SortedIds)
			{
				const uint64 Count = PixelCounts.FindRef(Id);
				if (Id != 0 && Count <= 8) ++TinyRegions;
				StatsCsv += FString::Printf(TEXT("%u,%llu\n"), Id, Count);
			}
			FString PairsCsv = TEXT("ID_A,ID_B\n");
			TArray<uint64> SortedPairs = AdjacencyPairs.Array();
			SortedPairs.Sort();
			for (uint64 Key : SortedPairs) PairsCsv += FString::Printf(TEXT("%u,%u\n"), static_cast<uint32>(Key >> 32), static_cast<uint32>(Key));
			IFileManager::Get().MakeDirectory(*OutputDirectory, true);
			if (!FFileHelper::SaveStringToFile(StatsCsv, *StatsPath, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM) ||
				!FFileHelper::SaveStringToFile(PairsCsv, *PairsPath, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM))
			{
				OutError = TEXT("Could not save SDF input audit CSV files."); return false;
			}
			const FString Report = FString::Printf(TEXT(
				"Input: exact in-memory uint32 IDs from location generator\nResolution: %d x %d\nUnique IDs including zero: %d\nID range: %u..%u\nZero ID: water/unassigned; pixels: %llu (%.6f%%)\nHorizontal transitions (all / nonzero): %llu / %llu\nVertical transitions (all / nonzero): %llu / %llu\nNonzero regions with <= 8 pixels: %llu\nAdjacency pairs: %d\nID buffer SHA-1: %s\nConnectivity: 4\nDistance geometry: %s\nPath mask scale: %d\nSDF simplify/smoothing/waviness: %.3f px / %d / %.3f px\nInclude zero boundaries: %s\nMap edge mode: wrap_x; clamp_y\nMax distance: %.3f px\nTile / halo: %d / %d px\nEstimated output buffer: %llu bytes\nEstimated path seed buffer: %llu bytes\nEstimated peak generation memory: %llu bytes\nAvailable physical memory at preflight: %llu bytes\nFree output-disk space: %s\nOutput: 16-bit grayscale PNG, unsigned UNORM, full source resolution\n"),
				GridWidth, GridHeight, PixelCounts.Num(), MinID, MaxID, ZeroPixels,
				100.0 * static_cast<double>(ZeroPixels) / TotalPixels,
				HorizontalTransitionsAll, HorizontalTransitionsNonZero, VerticalTransitionsAll, VerticalTransitionsNonZero,
				TinyRegions, AdjacencyPairs.Num(), *IdBufferSHA1, *GeometryName,
				Settings.bUseExactSpatialIndex && ExactCurveSegments && !ExactCurveSegments->IsEmpty() ? 0 : FieldScale,
				Settings.SimplificationTolerancePx, FMath::Clamp(Settings.SmoothingIterations, 0, 4),
				FMath::Clamp(Settings.WavinessPx, 0.0f, 4.0f),
				Settings.bIncludeZeroBoundaries ? TEXT("true") : TEXT("false"),
				MaxDistancePx, TileSize, Halo, TotalOutputBufferBytes, PathMaskBytes, EstimatedPeakBytes, AvailablePhysicalBytes,
				bDiskStatsAvailable ? *FString::Printf(TEXT("%llu bytes"), DiskFreeBytes) : TEXT("query unavailable"));
			if (!FFileHelper::SaveStringToFile(Report, *ReportPath, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM))
			{
				OutError = TEXT("Could not save SDF audit report."); return false;
			}

			if (Settings.bDryRun)
			{
				UE_LOG(LogTemp, Display, TEXT("Location SDF dry-run complete: %s; IDs=%d, zero=%.3f%%, pairs=%d. No SDF image written."),
					*ReportPath, PixelCounts.Num(), 100.0 * static_cast<double>(ZeroPixels) / TotalPixels, AdjacencyPairs.Num());
				return true;
			}
			if (AvailablePhysicalBytes > 0 && AvailablePhysicalBytes < EstimatedPeakBytes)
			{
				OutError = FString::Printf(TEXT("Insufficient available physical memory for the SDF estimate: need about %llu MiB, have %llu MiB."), EstimatedPeakBytes / (1024ull * 1024ull), AvailablePhysicalBytes / (1024ull * 1024ull));
				return false;
			}
			if (bDiskStatsAvailable && DiskFreeBytes < TotalOutputBufferBytes + 16ull * 1024ull * 1024ull)
			{
				OutError = FString::Printf(TEXT("Insufficient free disk space for the SDF outputs: reserve at least %llu MiB, have %llu MiB."), (TotalOutputBufferBytes + 16ull * 1024ull * 1024ull) / (1024ull * 1024ull), DiskFreeBytes / (1024ull * 1024ull));
				return false;
			}
			if (Settings.bUseExactSpatialIndex && ExactCurveSegments && !ExactCurveSegments->IsEmpty())
			{
				FUniformCurveSpatialIndex SpatialIndex;
				uint32 MaxLocationId = 0;
				if (bWriteNeighborLocationMap)
					for (const uint32 Id : RegionIds) MaxLocationId = FMath::Max(MaxLocationId, Id);
				if (bWriteNeighborLocationMap && MaxLocationId > 65535u)
				{
					OutError = TEXT("The adjacent-location ID map stores each side as uint16 and requires location IDs <= 65535.");
					return false;
				}
				if (!SpatialIndex.Build(*ExactCurveSegments, GridWidth, GridHeight, OutputBufferBytes * (bWriteNeighborLocationMap ? 4ull : 2ull), OutError)) return false;
				TArray<uint16> ExactEncodedSDF;
				ExactEncodedSDF.SetNumUninitialized(static_cast<int32>(PixelCount64));
				TArray<uint8> AdjacentLocationIds;
				if (bWriteNeighborLocationMap) AdjacentLocationIds.Init(0, static_cast<int32>(PixelCount64) * 4);
				const double MaxDistanceSquared = static_cast<double>(MaxDistancePx) * MaxDistancePx;
				const int32 ExactTilesX = FMath::DivideAndRoundUp(GridWidth, TileSize);
				const int32 ExactTilesY = FMath::DivideAndRoundUp(GridHeight, TileSize);
				const double ExactTileStart = FPlatformTime::Seconds();
				FThreadSafeCounter CompletedExactTiles;
				ParallelFor(ExactTilesX * ExactTilesY, [&SpatialIndex, &ExactEncodedSDF, &AdjacentLocationIds, bWriteNeighborLocationMap, GridWidth, GridHeight, TileSize,
					ExactTilesX, ExactTilesY, MaxDistancePx, MaxDistanceSquared, &CompletedExactTiles, ExactTileStart](const int32 TileIndex)
				{
					const double TileStart = FPlatformTime::Seconds();
					const int32 TileX = TileIndex % ExactTilesX;
					const int32 TileY = TileIndex / ExactTilesX;
					const int32 X0 = TileX * TileSize;
					const int32 X1 = FMath::Min(GridWidth, X0 + TileSize);
					const int32 Y0 = TileY * TileSize;
					const int32 Y1 = FMath::Min(GridHeight, Y0 + TileSize);
					for (int32 Y = Y0; Y < Y1; ++Y)
					{
						for (int32 X = X0; X < X1; ++X)
						{
							const FVector2d SamplePoint(X + 0.5, Y + 0.5);
							int32 NearestSegmentIndex = INDEX_NONE;
							const double DistanceSquared = SpatialIndex.NearestDistanceSquared(SamplePoint, MaxDistancePx,
								bWriteNeighborLocationMap ? &NearestSegmentIndex : nullptr);
							const float Distance = DistanceSquared < MaxDistanceSquared
								? static_cast<float>(FMath::Sqrt(DistanceSquared)) : MaxDistancePx;
							const int32 PixelIndex = Y * GridWidth + X;
							ExactEncodedSDF[PixelIndex] = static_cast<uint16>(FMath::RoundToInt(Distance / MaxDistancePx * 65535.0f));
							if (bWriteNeighborLocationMap && NearestSegmentIndex != INDEX_NONE && DistanceSquared < MaxDistanceSquared)
							{
								const FIntPoint Pair = SpatialIndex.LocationPairs[NearestSegmentIndex];
								if (Pair.X > 0 && Pair.Y > 0 && Pair.X <= 65535 && Pair.Y <= 65535)
								{
									uint8* EncodedPair = AdjacentLocationIds.GetData() + PixelIndex * 4;
									EncodedPair[0] = static_cast<uint8>(Pair.X & 0xff);
									EncodedPair[1] = static_cast<uint8>((Pair.X >> 8) & 0xff);
									EncodedPair[2] = static_cast<uint8>(Pair.Y & 0xff);
									EncodedPair[3] = static_cast<uint8>((Pair.Y >> 8) & 0xff);
								}
							}
						}
					}
					const int32 Done = CompletedExactTiles.Increment();
					UE_LOG(LogTemp, Display, TEXT("Exact spatial-index SDF tile %d/%d complete in %.2f s (%d,%d), elapsed %.2f s"),
						Done, ExactTilesX * ExactTilesY, FPlatformTime::Seconds() - TileStart, TileX, TileY, FPlatformTime::Seconds() - ExactTileStart);
				});
				if (!SaveSDF16(SDFPath, ExactEncodedSDF, GridWidth, GridHeight, OutError)) return false;
				if (bWriteNeighborLocationMap)
				{
					const FString PairPath = FPaths::Combine(FPaths::GetPath(SDFPath), TEXT("LocationBorderAdjacentIds.png"));
					if (!SaveAdjacentIdsRGBA8(PairPath, AdjacentLocationIds, GridWidth, GridHeight, OutError)) return false;
				}
				const FString ExactReport = Report + FString::Printf(TEXT("\nDistance algorithm: exact nearest point on adaptive polyline approximation of smoothed curves\nCurve approximation tolerance: <= 0.125 source pixels\nSpatial index: uniform %d-pixel cells; X wraps, Y clamps\nIndexed curve segments: %d\n"),
					FUniformCurveSpatialIndex::CellSize, SpatialIndex.Segments.Num());
				if (!FFileHelper::SaveStringToFile(ExactReport, *ReportPath, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM))
				{
					OutError = TEXT("Could not save exact spatial-index SDF audit report."); return false;
				}
				const FString ExactMetadata = FString::Printf(TEXT(
					"{\n  \"width\": %d,\n  \"height\": %d,\n  \"input_id_encoding\": \"exact uint32 IDs from generator; source PNG is RGB24 little-endian\",\n  \"id_buffer_sha1\": \"%s\",\n  \"distance_geometry\": \"%s\",\n  \"distance_algorithm\": \"exact nearest point on adaptive smoothed-curve polyline\",\n  \"curve_approximation_tolerance_px\": 0.125,\n  \"spatial_index\": \"uniform grid, %d px cells\",\n  \"indexed_curve_segments\": %d,\n  \"zero_id\": 0,\n  \"zero_semantics\": \"water/unassigned\",\n  \"include_zero_boundaries\": %s,\n  \"map_edge_mode\": \"wrap_x_clamp_y\",\n  \"max_distance_px\": %.6f,\n  \"tile_size\": %d,\n  \"encoding\": \"uint16_unorm: round(65535 * clamp(exact_distance_px,0,max_distance_px) / max_distance_px)\",\n  \"output_format\": \"grayscale 16-bit PNG\",\n  \"unique_ids_including_zero\": %d,\n  \"total_pixels\": %llu,\n  \"elapsed_seconds\": %.3f\n}\n"),
					GridWidth, GridHeight, *IdBufferSHA1, *GeometryName, FUniformCurveSpatialIndex::CellSize, SpatialIndex.Segments.Num(),
					Settings.bIncludeZeroBoundaries ? TEXT("true") : TEXT("false"), MaxDistancePx, TileSize,
					PixelCounts.Num(), TotalPixels, FPlatformTime::Seconds() - StartSeconds);
				if (!FFileHelper::SaveStringToFile(ExactMetadata, *MetadataPath, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM))
				{
					OutError = TEXT("Could not save exact spatial-index SDF metadata."); return false;
				}
				UE_LOG(LogTemp, Display, TEXT("Exact spatial-index SDF generated from %d curve segments: %s (%dx%d, uint16, %.2f s)"),
					SpatialIndex.Segments.Num(), *SDFPath, GridWidth, GridHeight, FPlatformTime::Seconds() - StartSeconds);
				return true;
			}

			TArray<uint16> EncodedSDF;
			EncodedSDF.SetNumUninitialized(static_cast<int32>(PixelCount64));
			const int32 NumTilesX = FMath::DivideAndRoundUp(GridWidth, TileSize);
			const int32 NumTilesY = FMath::DivideAndRoundUp(GridHeight, TileSize);
			const int32 FieldTileSize = TileSize * FieldScale;
			const float Infinity = 1.0e20f;
			for (int32 TileY = 0; TileY < NumTilesY; ++TileY)
			{
				for (int32 TileX = 0; TileX < NumTilesX; ++TileX)
				{
					const double TileStart = FPlatformTime::Seconds();
					const int32 X0 = TileX * FieldTileSize, X1 = FMath::Min(FieldWidth, X0 + FieldTileSize);
					const int32 Y0 = TileY * FieldTileSize, Y1 = FMath::Min(FieldHeight, Y0 + FieldTileSize);
					const int32 ExtX0 = X0 - FieldHalo, ExtX1 = X1 + FieldHalo;
					const int32 ExtY0 = FMath::Max(0, Y0 - FieldHalo), ExtY1 = FMath::Min(FieldHeight, Y1 + FieldHalo);
					const int32 ExtWidth = ExtX1 - ExtX0, ExtHeight = ExtY1 - ExtY0;
					const int32 ExtCount = ExtWidth * ExtHeight;
					TArray<float> Distances, Input, Output;
					Distances.Init(Infinity, ExtCount);
					bool bHasSeed = false;
					auto WrappedX = [FieldWidth](const int32 X) { const int32 Mod = X % FieldWidth; return Mod < 0 ? Mod + FieldWidth : Mod; };
					auto IdAt = [&](const int32 X, const int32 Y) -> uint32 { return RegionIds[(Y / FieldScale) * GridWidth + WrappedX(X) / FieldScale]; };
					for (int32 EY = 0; EY < ExtHeight; ++EY)
					{
						const int32 GlobalY = ExtY0 + EY;
						for (int32 EX = 0; EX < ExtWidth; ++EX)
						{
							const int32 GlobalX = ExtX0 + EX;
							bool bBoundary = false;
							if (SupersampledPathMask)
						{
								bBoundary = (*SupersampledPathMask)[GlobalY * FieldWidth + WrappedX(GlobalX)] > 0;
								// The path exporter does not join the cylindrical map seam, so add
								// its exact categorical transition at the two equivalent edge columns.
								if (!bBoundary && (GlobalX == 0 || GlobalX == FieldWidth - 1))
								{
									const int32 SourceY = FMath::Clamp(GlobalY / FieldScale, 0, GridHeight - 1);
									const uint32 First = RegionIds[SourceY * GridWidth];
									const uint32 Last = RegionIds[SourceY * GridWidth + GridWidth - 1];
									// This is only the location-to-location seam fallback. Coastline
									// seam seeds come from the explicit land/water mask below.
									bBoundary = First != Last && First != 0 && Last != 0;
								}
						}
							else
						{
								const uint32 Id = IdAt(GlobalX, GlobalY);
								if (!Settings.bIncludeZeroBoundaries && Id == 0) continue;
								const uint32 Left = IdAt(GlobalX - 1, GlobalY), Right = IdAt(GlobalX + 1, GlobalY);
								bBoundary |= Left != Id && (Settings.bIncludeZeroBoundaries || Left != 0);
								bBoundary |= Right != Id && (Settings.bIncludeZeroBoundaries || Right != 0);
								if (GlobalY >= FieldScale)
								{
									const uint32 Up = IdAt(GlobalX, GlobalY - 1);
									bBoundary |= Up != Id && (Settings.bIncludeZeroBoundaries || Up != 0);
								}
								if (GlobalY + FieldScale < FieldHeight)
								{
									const uint32 Down = IdAt(GlobalX, GlobalY + 1);
									bBoundary |= Down != Id && (Settings.bIncludeZeroBoundaries || Down != 0);
								}
						}
						if (bBoundary) { Distances[EY * ExtWidth + EX] = 0.0f; bHasSeed = true; }
						}
					}
					if (bHasSeed)
					{
						Input.SetNumUninitialized(FMath::Max(ExtWidth, ExtHeight));
						Output.SetNumUninitialized(Input.Num());
						TArray<int32> Envelope; Envelope.SetNumUninitialized(Input.Num());
						TArray<double> Intersections; Intersections.SetNumUninitialized(Input.Num() + 1);
						for (int32 Y = 0; Y < ExtHeight; ++Y)
						{
							DistanceTransform1D(Distances.GetData() + Y * ExtWidth, ExtWidth, Output.GetData(), Envelope, Intersections);
							FMemory::Memcpy(Distances.GetData() + Y * ExtWidth, Output.GetData(), ExtWidth * sizeof(float));
						}
						for (int32 X = 0; X < ExtWidth; ++X)
					{
						for (int32 Y = 0; Y < ExtHeight; ++Y) Input[Y] = Distances[Y * ExtWidth + X];
						DistanceTransform1D(Input.GetData(), ExtHeight, Output.GetData(), Envelope, Intersections);
						for (int32 Y = 0; Y < ExtHeight; ++Y) Distances[Y * ExtWidth + X] = Output[Y];
						}
					}
					const int32 SourceX0 = TileX * TileSize, SourceX1 = FMath::Min(GridWidth, SourceX0 + TileSize);
					const int32 SourceY0 = TileY * TileSize, SourceY1 = FMath::Min(GridHeight, SourceY0 + TileSize);
					for (int32 Y = SourceY0; Y < SourceY1; ++Y)
					{
						const int32 FieldY = Y * FieldScale + FieldScale / 2;
						const int32 EY = FieldY - ExtY0;
						for (int32 X = SourceX0; X < SourceX1; ++X)
						{
							const int32 FieldX = X * FieldScale + FieldScale / 2;
							const int32 EX = FieldX - ExtX0;
						float Distance = MaxDistancePx;
							if (bHasSeed) Distance = FMath::Clamp((FMath::Sqrt(Distances[EY * ExtWidth + EX]) - 0.5f) / FieldScale, 0.0f, MaxDistancePx);
						EncodedSDF[Y * GridWidth + X] = static_cast<uint16>(FMath::RoundToInt(Distance / MaxDistancePx * 65535.0f));
						}
					}
					UE_LOG(LogTemp, Display, TEXT("Location SDF tile %d/%d complete in %.2f s (%d,%d)"), TileY * NumTilesX + TileX + 1, NumTilesX * NumTilesY, FPlatformTime::Seconds() - TileStart, TileX, TileY);
				}
			}
			if (!SaveSDF16(SDFPath, EncodedSDF, GridWidth, GridHeight, OutError)) return false;
			const FString Metadata = FString::Printf(TEXT(
				"{\n  \"width\": %d,\n  \"height\": %d,\n  \"input_id_encoding\": \"exact uint32 IDs from generator; source PNG is RGB24 little-endian\",\n  \"id_buffer_sha1\": \"%s\",\n  \"distance_geometry\": \"%s\",\n  \"path_mask_scale\": %d,\n  \"sdf_simplification_tolerance_px\": %.6f,\n  \"sdf_smoothing_iterations\": %d,\n  \"sdf_waviness_px\": %.6f,\n  \"zero_id\": 0,\n  \"zero_semantics\": \"water/unassigned\",\n  \"include_zero_boundaries\": %s,\n  \"connectivity\": 4,\n  \"map_edge_mode\": \"wrap_x_clamp_y\",\n  \"max_distance_px\": %.6f,\n  \"tile_size\": %d,\n  \"halo_px\": %d,\n  \"encoding\": \"uint16_unorm: round(65535 * clamp((sqrt(EDT)-0.5)/path_mask_scale,0,max_distance_px) / max_distance_px)\",\n  \"output_format\": \"grayscale 16-bit PNG\",\n  \"unique_ids_including_zero\": %d,\n  \"total_pixels\": %llu,\n  \"elapsed_seconds\": %.3f\n}\n"),
				GridWidth, GridHeight, *IdBufferSHA1, *GeometryName, FieldScale,
				Settings.SimplificationTolerancePx, FMath::Clamp(Settings.SmoothingIterations, 0, 4),
				FMath::Clamp(Settings.WavinessPx, 0.0f, 4.0f),
				Settings.bIncludeZeroBoundaries ? TEXT("true") : TEXT("false"), MaxDistancePx,
				TileSize, Halo, PixelCounts.Num(), TotalPixels, FPlatformTime::Seconds() - StartSeconds);
			if (!FFileHelper::SaveStringToFile(Metadata, *MetadataPath, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM))
			{
				OutError = TEXT("Could not save SDF metadata JSON."); return false;
			}
			UE_LOG(LogTemp, Display, TEXT("Location SDF generated from %s: %s (%dx%d, uint16, %.2f s)"), *GeometryName, *SDFPath, GridWidth, GridHeight, FPlatformTime::Seconds() - StartSeconds);
			return true;
		}
	}

	bool BuildSelectedBoundarySDF(
		const FString& LocationBorderPathsCsvPath,
		const TArray<int32>& EntityByLocation,
		const int32 SelectedEntityID,
		const int32 OutputWidth,
		const int32 OutputHeight,
		const float MaxDistancePx,
		TArray<FIntPoint>& OutTileCoordinates,
		TArray<uint16>& OutPackedTileValues,
		FString& OutError,
		const TArray<int32>* DirtyLocationIDs,
		TArray<FIntPoint>* OutAllActiveTileCoordinates)
	{
		const int64 PixelCount = static_cast<int64>(OutputWidth) * OutputHeight;
		if (SelectedEntityID <= 0 || OutputWidth < 2 || OutputHeight < 2 || PixelCount > MAX_int32 || MaxDistancePx <= 0.0f)
		{
			OutError = TEXT("Invalid selected-boundary SDF inputs.");
			return false;
		}
		OutTileCoordinates.Reset();
		OutPackedTileValues.Reset();
		if (OutAllActiveTileCoordinates) OutAllActiveTileCoordinates->Reset();

		const double StartSeconds = FPlatformTime::Seconds();
		double CacheElapsedMs = 0.0;
		bool bPathCacheHit = false;
		const TSharedPtr<const FRuntimeBorderPathCache> PathCache = GetRuntimeBorderPathCache(LocationBorderPathsCsvPath, OutError, CacheElapsedMs, bPathCacheHit);
		if (!PathCache.IsValid()) return false;

		const double FilterStartSeconds = FPlatformTime::Seconds();
		TArray<FExactSDFSegment> SelectedSegments;
		TArray<FVector2d> PathPoints;
		PathPoints.Reserve(64);
		TSet<int32> CandidatePathIDSet;
		for (int32 LocationID = 1; LocationID < EntityByLocation.Num(); ++LocationID)
		{
			if (EntityByLocation[LocationID] != SelectedEntityID || !PathCache->PathIDsByLocation.IsValidIndex(LocationID)) continue;
			for (const int32 PathID : PathCache->PathIDsByLocation[LocationID]) CandidatePathIDSet.Add(PathID);
		}
		TArray<int32> CandidatePathIDs = CandidatePathIDSet.Array();
		CandidatePathIDs.Sort();
		for (const int32 PathID : CandidatePathIDs)
		{
			if (!PathCache->PathIndexByID.IsValidIndex(PathID) || PathCache->PathIndexByID[PathID] == INDEX_NONE) continue;
			const FRuntimeBorderPath& Path = PathCache->Paths[PathCache->PathIndexByID[PathID]];
			// The shared path CSV also contains land/coast paths (RegionID 0).
			// This map is for political/location borders only, so keep land/land edges.
			if (Path.LocationA == 0 || Path.LocationB == 0) continue;
			if (!EntityByLocation.IsValidIndex(static_cast<int32>(Path.LocationA)) ||
				!EntityByLocation.IsValidIndex(static_cast<int32>(Path.LocationB))) continue;
			const int32 EntityA = EntityByLocation[Path.LocationA];
			const int32 EntityB = EntityByLocation[Path.LocationB];
			if ((EntityA == SelectedEntityID) == (EntityB == SelectedEntityID)) continue;

			PathPoints.Reset();
			for (int32 PointIndex = 0; PointIndex < Path.PointCount; ++PointIndex)
			{
				const FVector2f& CachedPoint = PathCache->Points[Path.PointStart + PointIndex];
				PathPoints.Emplace(static_cast<double>(CachedPoint.X) * (OutputWidth - 1), static_cast<double>(CachedPoint.Y) * (OutputHeight - 1));
			}
			AppendSplineSegments(SelectedSegments, PathPoints, Path.LocationA, Path.LocationB);
		}
		const double FilterElapsedMs = (FPlatformTime::Seconds() - FilterStartSeconds) * 1000.0;

		const double IndexStartSeconds = FPlatformTime::Seconds();
		FUniformCurveSpatialIndex SpatialIndex;
		if (!SelectedSegments.IsEmpty() && !SpatialIndex.Build(SelectedSegments, OutputWidth, OutputHeight, 0, OutError)) return false;
		const double IndexElapsedMs = (FPlatformTime::Seconds() - IndexStartSeconds) * 1000.0;

		// Only tiles touched by a selected curve plus the saturated-distance radius need distance queries.
		// Pixels outside these sparse tiles remain saturated on the persistent GPU texture.
		const double TileSetupStartSeconds = FPlatformTime::Seconds();
		constexpr int32 TileSize = RuntimeSelectedSDFTileSize;
		const int32 TilesX = FMath::DivideAndRoundUp(OutputWidth, TileSize);
		const int32 TilesY = FMath::DivideAndRoundUp(OutputHeight, TileSize);
		TArray<uint8> ActiveTiles;
		ActiveTiles.Init(0, TilesX * TilesY);
		const double Expand = FMath::Clamp(static_cast<double>(MaxDistancePx), 1.0, 512.0);
		for (const FExactSDFSegment& Segment : SelectedSegments)
		{
			const int32 RawTileX0 = FMath::FloorToInt((FMath::Min(Segment.Ax, Segment.Bx) - Expand) / TileSize);
			const int32 RawTileX1 = FMath::FloorToInt((FMath::Max(Segment.Ax, Segment.Bx) + Expand) / TileSize);
			const int32 TileY0 = FMath::Clamp(FMath::FloorToInt((FMath::Min(Segment.Ay, Segment.By) - Expand) / TileSize), 0, TilesY - 1);
			const int32 TileY1 = FMath::Clamp(FMath::FloorToInt((FMath::Max(Segment.Ay, Segment.By) + Expand) / TileSize), 0, TilesY - 1);
			if (RawTileX1 - RawTileX0 + 1 >= TilesX)
			{
				for (int32 TileY = TileY0; TileY <= TileY1; ++TileY)
					for (int32 TileX = 0; TileX < TilesX; ++TileX) ActiveTiles[TileY * TilesX + TileX] = 1;
				continue;
			}
			for (int32 TileY = TileY0; TileY <= TileY1; ++TileY)
				for (int32 RawTileX = RawTileX0; RawTileX <= RawTileX1; ++RawTileX)
				{
					const int32 TileX = (RawTileX % TilesX + TilesX) % TilesX;
					ActiveTiles[TileY * TilesX + TileX] = 1;
				}
		}
		TArray<FIntPoint> AllActiveTiles;
		for (int32 Index = 0; Index < ActiveTiles.Num(); ++Index)
			if (ActiveTiles[Index]) AllActiveTiles.Emplace(Index % TilesX, Index / TilesX);
		if (OutAllActiveTileCoordinates) *OutAllActiveTileCoordinates = AllActiveTiles;

		const bool bPartialUpdate = DirtyLocationIDs && !DirtyLocationIDs->IsEmpty();
		TArray<uint8> TilesToRecompute = ActiveTiles;
		if (bPartialUpdate)
		{
			TilesToRecompute.Init(0, TilesX * TilesY);
			auto MarkPathBounds = [&](const FRuntimeBorderPath& Path)
			{
				if (Path.PointCount < 2) return;
				double MinX = TNumericLimits<double>::Max(), MinY = TNumericLimits<double>::Max();
				double MaxX = -TNumericLimits<double>::Max(), MaxY = -TNumericLimits<double>::Max();
				for (int32 PointIndex = 0; PointIndex < Path.PointCount; ++PointIndex)
				{
					const FVector2f& Point = PathCache->Points[Path.PointStart + PointIndex];
					const double X = static_cast<double>(Point.X) * (OutputWidth - 1);
					const double Y = static_cast<double>(Point.Y) * (OutputHeight - 1);
					MinX = FMath::Min(MinX, X); MaxX = FMath::Max(MaxX, X);
					MinY = FMath::Min(MinY, Y); MaxY = FMath::Max(MaxY, Y);
				}
				const int32 RawTileX0 = FMath::FloorToInt((MinX - Expand - 2.0) / TileSize);
				const int32 RawTileX1 = FMath::FloorToInt((MaxX + Expand + 2.0) / TileSize);
				const int32 TileY0 = FMath::Clamp(FMath::FloorToInt((MinY - Expand - 2.0) / TileSize), 0, TilesY - 1);
				const int32 TileY1 = FMath::Clamp(FMath::FloorToInt((MaxY + Expand + 2.0) / TileSize), 0, TilesY - 1);
				if (RawTileX1 - RawTileX0 + 1 >= TilesX)
				{
					for (int32 TileY = TileY0; TileY <= TileY1; ++TileY)
						for (int32 TileX = 0; TileX < TilesX; ++TileX) TilesToRecompute[TileY * TilesX + TileX] = 1;
					return;
				}
				for (int32 TileY = TileY0; TileY <= TileY1; ++TileY)
					for (int32 RawTileX = RawTileX0; RawTileX <= RawTileX1; ++RawTileX)
					{
						const int32 TileX = (RawTileX % TilesX + TilesX) % TilesX;
						TilesToRecompute[TileY * TilesX + TileX] = 1;
					}
			};
			for (const int32 LocationID : *DirtyLocationIDs)
				if (PathCache->PathIDsByLocation.IsValidIndex(LocationID))
					for (const int32 PathID : PathCache->PathIDsByLocation[LocationID])
						if (PathCache->PathIndexByID.IsValidIndex(PathID) && PathCache->PathIndexByID[PathID] != INDEX_NONE)
							MarkPathBounds(PathCache->Paths[PathCache->PathIndexByID[PathID]]);
		}
		TArray<int32> TileIndicesToRecompute;
		for (int32 Index = 0; Index < TilesToRecompute.Num(); ++Index) if (TilesToRecompute[Index]) TileIndicesToRecompute.Add(Index);
		const double TileSetupElapsedMs = (FPlatformTime::Seconds() - TileSetupStartSeconds) * 1000.0;
		const double SparseTileInitStartSeconds = FPlatformTime::Seconds();
		OutTileCoordinates.SetNumUninitialized(TileIndicesToRecompute.Num());
		OutPackedTileValues.Init(MAX_uint16, TileIndicesToRecompute.Num() * TileSize * TileSize);
		for (int32 Index = 0; Index < TileIndicesToRecompute.Num(); ++Index)
		{
			const int32 TileIndex = TileIndicesToRecompute[Index];
			OutTileCoordinates[Index] = FIntPoint(TileIndex % TilesX, TileIndex / TilesX);
		}
		const double SparseTileInitElapsedMs = (FPlatformTime::Seconds() - SparseTileInitStartSeconds) * 1000.0;

		const double DistanceStartSeconds = FPlatformTime::Seconds();
		ParallelFor(TileIndicesToRecompute.Num(), [&](const int32 ActiveIndex)
		{
			const int32 TileIndex = TileIndicesToRecompute[ActiveIndex];
			const int32 TileX = TileIndex % TilesX;
			const int32 TileY = TileIndex / TilesX;
			const int32 X0 = TileX * TileSize, X1 = FMath::Min(OutputWidth, X0 + TileSize);
			const int32 Y0 = TileY * TileSize, Y1 = FMath::Min(OutputHeight, Y0 + TileSize);
			uint16* TileValues = OutPackedTileValues.GetData() + ActiveIndex * TileSize * TileSize;
			if (SelectedSegments.IsEmpty()) return; // initialized to saturated distance; this clears removed edges.
			for (int32 Y = Y0; Y < Y1; ++Y)
				for (int32 X = X0; X < X1; ++X)
				{
					const double DistanceSq = SpatialIndex.NearestDistanceSquared(FVector2d(X + 0.5, Y + 0.5), MaxDistancePx);
					const double Distance = FMath::Min(static_cast<double>(MaxDistancePx), FMath::Sqrt(DistanceSq));
					TileValues[(Y - Y0) * TileSize + (X - X0)] = static_cast<uint16>(FMath::RoundToInt(Distance / MaxDistancePx * 65535.0));
				}
		});
		const double DistanceElapsedMs = (FPlatformTime::Seconds() - DistanceStartSeconds) * 1000.0;

		UE_LOG(LogTemp, Display, TEXT("Selected SDF entity %d (%dx%d): cache %s %.1f ms; filter+curves %.1f ms; index %.1f ms; tile setup %.1f ms; sparse tile init %.1f ms; distance %.1f ms; total %.1f ms; segments %d; active tiles %d; recomputed tiles %d/%d (%.1f%%); sparse output %.2f MiB / full %.2f MiB; incremental=%s."),
			SelectedEntityID, OutputWidth, OutputHeight, bPathCacheHit ? TEXT("hit") : TEXT("miss"), CacheElapsedMs, FilterElapsedMs,
			IndexElapsedMs, TileSetupElapsedMs, SparseTileInitElapsedMs, DistanceElapsedMs, (FPlatformTime::Seconds() - StartSeconds) * 1000.0,
			SelectedSegments.Num(), AllActiveTiles.Num(), TileIndicesToRecompute.Num(), ActiveTiles.Num(), ActiveTiles.Num() > 0 ? 100.0f * TileIndicesToRecompute.Num() / ActiveTiles.Num() : 0.0f,
			static_cast<double>(OutTileCoordinates.Num()) * TileSize * TileSize * sizeof(uint16) / (1024.0 * 1024.0),
			static_cast<double>(PixelCount) * sizeof(uint16) / (1024.0 * 1024.0), bPartialUpdate ? TEXT("yes") : TEXT("no"));
		return true;
	}

	bool BuildIncrementalStateBorderSDF(
		const FString& LocationBorderPathsCsvPath,
		const TArray<int32>& StateByLocation,
		const TArray<int32>& DirtyLocationIDs,
		const int32 OutputWidth,
		const int32 OutputHeight,
		const float MaxDistancePx,
		TArray<FIntPoint>& OutTileCoordinates,
		TArray<uint16>& OutPackedTileValues,
		FString& OutError)
	{
		OutError.Reset();
		OutTileCoordinates.Reset();
		OutPackedTileValues.Reset();
		if (OutputWidth != 8192 || OutputHeight != 4096 || StateByLocation.Num() < 2 || DirtyLocationIDs.IsEmpty() || MaxDistancePx <= 0.0f)
		{
			OutError = TEXT("Runtime state-border SDF expects an 8192x4096 output, current state ownership, dirty locations, and a positive distance range.");
			return false;
		}

		const double StartedAt = FPlatformTime::Seconds();
		double PathCacheMs = 0.0;
		bool bPathCacheHit = false;
		const TSharedPtr<const FRuntimeBorderPathCache> PathCache = GetRuntimeBorderPathCache(LocationBorderPathsCsvPath, OutError, PathCacheMs, bPathCacheHit);
		if (!PathCache.IsValid()) return false;
		double GeometryCacheMs = 0.0;
		bool bGeometryCacheHit = false;
		const TSharedPtr<const FRuntimeStateBorderGeometry> Geometry = GetRuntimeStateBorderGeometry(
			LocationBorderPathsCsvPath, PathCache, OutError, GeometryCacheMs, bGeometryCacheHit);
		if (!Geometry.IsValid()) return false;

		const double FilterStartedAt = FPlatformTime::Seconds();
		TSet<int32> DirtyPathIDs;
		for (const int32 LocationID : DirtyLocationIDs)
			if (PathCache->PathIDsByLocation.IsValidIndex(LocationID))
				for (const int32 PathID : PathCache->PathIDsByLocation[LocationID]) DirtyPathIDs.Add(PathID);

		TArray<FExactSDFSegment> ActiveSegments;
		ActiveSegments.Reserve(Geometry->Segments.Num() / 4);
		for (const FRuntimeBorderPath& Path : PathCache->Paths)
		{
			if (Path.LocationA == 0 || Path.LocationB == 0 ||
				!StateByLocation.IsValidIndex(static_cast<int32>(Path.LocationA)) ||
				!StateByLocation.IsValidIndex(static_cast<int32>(Path.LocationB)) ||
				StateByLocation[Path.LocationA] == StateByLocation[Path.LocationB] ||
				!Geometry->SegmentRangeByPathID.IsValidIndex(Path.PathID)) continue;
			const FIntPoint Range = Geometry->SegmentRangeByPathID[Path.PathID];
			if (Range.Y > 0) ActiveSegments.Append(Geometry->Segments.GetData() + Range.X, Range.Y);
		}
		const double FilterMs = (FPlatformTime::Seconds() - FilterStartedAt) * 1000.0;

		constexpr int32 TileSize = RuntimeSelectedSDFTileSize;
		const int32 TilesX = FMath::DivideAndRoundUp(OutputWidth, TileSize);
		const int32 TilesY = FMath::DivideAndRoundUp(OutputHeight, TileSize);
		TArray<uint8> DirtyTiles;
		DirtyTiles.Init(0, TilesX * TilesY);
		const double Expand = FMath::Clamp(static_cast<double>(MaxDistancePx), 1.0, 512.0) + 2.0;
		const double TileStartedAt = FPlatformTime::Seconds();
		for (const int32 PathID : DirtyPathIDs)
		{
			if (!PathCache->PathIndexByID.IsValidIndex(PathID) || PathCache->PathIndexByID[PathID] == INDEX_NONE) continue;
			const FRuntimeBorderPath& Path = PathCache->Paths[PathCache->PathIndexByID[PathID]];
			if (Path.PointCount < 2 || !Geometry->SegmentRangeByPathID.IsValidIndex(PathID) || Geometry->SegmentRangeByPathID[PathID].Y == 0) continue;
			double MinX = TNumericLimits<double>::Max(), MinY = TNumericLimits<double>::Max();
			double MaxX = -TNumericLimits<double>::Max(), MaxY = -TNumericLimits<double>::Max();
			for (int32 PointIndex = 0; PointIndex < Path.PointCount; ++PointIndex)
			{
				const FVector2f& Point = PathCache->Points[Path.PointStart + PointIndex];
				const double X = static_cast<double>(Point.X) * (OutputWidth - 1);
				const double Y = static_cast<double>(Point.Y) * (OutputHeight - 1);
				MinX = FMath::Min(MinX, X); MaxX = FMath::Max(MaxX, X);
				MinY = FMath::Min(MinY, Y); MaxY = FMath::Max(MaxY, Y);
			}
			const int32 RawTileX0 = FMath::FloorToInt((MinX - Expand) / TileSize);
			const int32 RawTileX1 = FMath::FloorToInt((MaxX + Expand) / TileSize);
			const int32 TileY0 = FMath::Clamp(FMath::FloorToInt((MinY - Expand) / TileSize), 0, TilesY - 1);
			const int32 TileY1 = FMath::Clamp(FMath::FloorToInt((MaxY + Expand) / TileSize), 0, TilesY - 1);
			if (RawTileX1 - RawTileX0 + 1 >= TilesX)
			{
				for (int32 TileY = TileY0; TileY <= TileY1; ++TileY)
					for (int32 TileX = 0; TileX < TilesX; ++TileX) DirtyTiles[TileY * TilesX + TileX] = 1;
				continue;
			}
			for (int32 TileY = TileY0; TileY <= TileY1; ++TileY)
				for (int32 RawTileX = RawTileX0; RawTileX <= RawTileX1; ++RawTileX)
				{
					const int32 TileX = (RawTileX % TilesX + TilesX) % TilesX;
					DirtyTiles[TileY * TilesX + TileX] = 1;
				}
		}
		TArray<int32> DirtyTileIndices;
		for (int32 TileIndex = 0; TileIndex < DirtyTiles.Num(); ++TileIndex)
			if (DirtyTiles[TileIndex]) DirtyTileIndices.Add(TileIndex);
		OutTileCoordinates.SetNumUninitialized(DirtyTileIndices.Num());
		OutPackedTileValues.Init(MAX_uint16, DirtyTileIndices.Num() * TileSize * TileSize);
		for (int32 Index = 0; Index < DirtyTileIndices.Num(); ++Index)
			OutTileCoordinates[Index] = FIntPoint(DirtyTileIndices[Index] % TilesX, DirtyTileIndices[Index] / TilesX);
		const double TileSetupMs = (FPlatformTime::Seconds() - TileStartedAt) * 1000.0;

		const double IndexStartedAt = FPlatformTime::Seconds();
		FUniformCurveSpatialIndex SpatialIndex;
		if (!ActiveSegments.IsEmpty() && !SpatialIndex.Build(ActiveSegments, OutputWidth, OutputHeight, 0, OutError)) return false;
		const double IndexMs = (FPlatformTime::Seconds() - IndexStartedAt) * 1000.0;
		const double DistanceStartedAt = FPlatformTime::Seconds();
		ParallelFor(DirtyTileIndices.Num(), [&](const int32 ActiveTileIndex)
		{
			const int32 TileIndex = DirtyTileIndices[ActiveTileIndex];
			const int32 TileX = TileIndex % TilesX;
			const int32 TileY = TileIndex / TilesX;
			const int32 X0 = TileX * TileSize, X1 = FMath::Min(OutputWidth, X0 + TileSize);
			const int32 Y0 = TileY * TileSize, Y1 = FMath::Min(OutputHeight, Y0 + TileSize);
			uint16* TileValues = OutPackedTileValues.GetData() + ActiveTileIndex * TileSize * TileSize;
			if (ActiveSegments.IsEmpty()) return;
			for (int32 Y = Y0; Y < Y1; ++Y)
				for (int32 X = X0; X < X1; ++X)
				{
					const double DistanceSquared = SpatialIndex.NearestDistanceSquared(FVector2d(X + 0.5, Y + 0.5), MaxDistancePx);
					const double Distance = FMath::Min(static_cast<double>(MaxDistancePx), FMath::Sqrt(DistanceSquared));
					TileValues[(Y - Y0) * TileSize + X - X0] = static_cast<uint16>(FMath::RoundToInt(Distance / MaxDistancePx * 65535.0));
				}
		});
		const double DistanceMs = (FPlatformTime::Seconds() - DistanceStartedAt) * 1000.0;
		UE_LOG(LogTemp, Display, TEXT("State-border SDF sparse rebuild (%dx%d): %d dirty locations, %d affected paths, %d active curves/%d segments; cache %.1f ms; filter %.1f ms; dirty tiles %.1f ms; index %.1f ms; distance %.1f ms; total %.1f ms; output %.2f MiB."),
			OutputWidth, OutputHeight, DirtyLocationIDs.Num(), DirtyPathIDs.Num(), ActiveSegments.Num(), SpatialIndex.Segments.Num(),
			PathCacheMs + GeometryCacheMs, FilterMs, TileSetupMs, IndexMs, DistanceMs, (FPlatformTime::Seconds() - StartedAt) * 1000.0,
			static_cast<double>(OutPackedTileValues.Num() * sizeof(uint16)) / (1024.0 * 1024.0));
		return true;
	}

	bool Export(
		const TArray<uint32>& RegionIds,
		const TArray<uint8>* LandWaterMask,
		const int32 GridWidth,
		const int32 GridHeight,
		const int32 OutputWidth,
		const int32 OutputHeight,
		const int32 SmoothingIterations,
		const float BorderRadiusPixels,
		const float BorderWaviness,
		const FLocationBoundarySDFSettings& SDFSettings,
		const FString& MaskPath,
		const FString& SDFPath,
		const FString& PathsCsvPath,
		FString& OutError,
		TArray<uint32>* OutSmoothedLocationIds,
		bool* OutSmoothedIdsTopologyValid,
		bool* OutSmoothedIdsCanBeCanonical)
	{
		OutError.Reset();
		if (OutSmoothedLocationIds) OutSmoothedLocationIds->Reset();
		if (OutSmoothedIdsTopologyValid) *OutSmoothedIdsTopologyValid = false;
		if (OutSmoothedIdsCanBeCanonical) *OutSmoothedIdsCanBeCanonical = false;
		if (GridWidth < 2 || GridHeight < 2 || OutputWidth < 2 || OutputHeight < 2 || RegionIds.Num() != GridWidth * GridHeight)
		{
			OutError = TEXT("Invalid region-ID grid supplied to border pipeline.");
			return false;
		}
		if (LandWaterMask && LandWaterMask->Num() != RegionIds.Num())
		{
			OutError = TEXT("The land/water mask dimensions do not match the location ID raster.");
			return false;
		}
		if (SDFSettings.bIncludeZeroBoundaries && !LandWaterMask)
		{
			OutError = TEXT("Including coastline boundaries requires a matching, explicit land/water mask.");
			return false;
		}
		if (SDFSettings.bDryRun)
			return BuildLocationBorderSDF(RegionIds, GridWidth, GridHeight, SDFPath, SDFSettings, OutError);

		TArray<FSegment> Segments;
		Segments.Reserve(FMath::Max(1024, GridWidth * GridHeight / 80));
		auto AddSegment = [&](const uint32 FirstId, const uint32 SecondId,
			const int32 X1, const int32 Y1, const int32 X2, const int32 Y2)
		{
			// Preserve the existing vector-path and border-mesh behavior.
			if (FirstId == SecondId) return;
			FSegment Segment;
			const uint32 RegionA = FMath::Min(FirstId, SecondId);
			const uint32 RegionB = FMath::Max(FirstId, SecondId);
			Segment.PairKey = (static_cast<uint64>(RegionA) << 32) | RegionB;
			Segment.NodeA = MakeNodeKey(X1, Y1);
			Segment.NodeB = MakeNodeKey(X2, Y2);
			Segments.Add(MoveTemp(Segment));
		};

		for (int32 Y = 0; Y < GridHeight; ++Y)
		{
			for (int32 X = 0; X < GridWidth; ++X)
			{
				const int32 CellIndex = Y * GridWidth + X;
				const uint32 Id = RegionIds[CellIndex];
				if (X + 1 < GridWidth)
				{
					const int32 OtherIndex = CellIndex + 1;
					AddSegment(Id, RegionIds[OtherIndex],
						2 * X + 1, FMath::Max(0, 2 * Y - 1), 2 * X + 1, FMath::Min(2 * (GridHeight - 1), 2 * Y + 1));
				}
				if (Y + 1 < GridHeight)
				{
					const int32 OtherIndex = CellIndex + GridWidth;
					AddSegment(Id, RegionIds[OtherIndex],
						FMath::Max(0, 2 * X - 1), 2 * Y + 1, FMath::Min(2 * (GridWidth - 1), 2 * X + 1), 2 * Y + 1);
				}
			}
		}

		TArray<FHalfEdge> HalfEdges;
		HalfEdges.Reserve(Segments.Num() * 2);
		for (int32 Index = 0; Index < Segments.Num(); ++Index)
		{
			HalfEdges.Add({ Segments[Index].PairKey, Segments[Index].NodeA, Index });
			HalfEdges.Add({ Segments[Index].PairKey, Segments[Index].NodeB, Index });
		}
		HalfEdges.Sort([](const FHalfEdge& A, const FHalfEdge& B)
		{
			return A.PairKey == B.PairKey ? A.NodeKey < B.NodeKey : A.PairKey < B.PairKey;
		});

		TArray<uint8> Visited;
		Visited.Init(0, Segments.Num());
		TArray<uint8> BorderMask;
		BorderMask.Init(0, OutputWidth * OutputHeight);
		// Keep the render preview at its existing resolution, but derive the SDF
		// from the same smoothed splines at 2x resolution for subpixel placement.
		constexpr int32 SDFPathMaskScale = 2;
		const bool bNeedSDFPathMask = !SDFSettings.bUseExactSpatialIndex || SDFSettings.bIncludeZeroBoundaries;
		const int64 SDFPathMaskPixelCount = static_cast<int64>(GridWidth) * GridHeight * SDFPathMaskScale * SDFPathMaskScale;
		if (bNeedSDFPathMask && SDFPathMaskPixelCount > MAX_int32)
		{
			OutError = TEXT("The 2x smoothed-path SDF mask exceeds the supported raster size.");
			return false;
		}
		TArray<uint8> SDFPathMask;
		TArray<FExactSDFSegment> ExactSDFSegments;
		const uint64 AvailableForPathMask = bNeedSDFPathMask ? FPlatformMemory::GetStats().AvailablePhysical : 0;
		if (bNeedSDFPathMask && AvailableForPathMask > 0 && AvailableForPathMask < static_cast<uint64>(SDFPathMaskPixelCount) + 256ull * 1024ull * 1024ull)
		{
			OutError = FString::Printf(TEXT("Not enough available memory for the 2x smoothed-path SDF mask: need at least %llu MiB plus working memory."),
				(static_cast<uint64>(SDFPathMaskPixelCount) + 1024ull * 1024ull - 1) / (1024ull * 1024ull));
			return false;
		}
		if (bNeedSDFPathMask) SDFPathMask.Init(0, static_cast<int32>(SDFPathMaskPixelCount));
		TArray<uint8> SmoothedIdBoundaryEdges;
		if (OutSmoothedLocationIds)
		{
			// Peak extra memory also includes the flood-fill queue, which can grow
			// to one int32 per land pixel in the worst case.
			const uint64 AdditionalRasterBytes = static_cast<uint64>(GridWidth) * GridHeight * (2 * sizeof(uint32) + sizeof(uint16) + sizeof(uint8))
				+ (static_cast<uint64>(GridWidth) * GridHeight + 7ull) / 8ull + 256ull * 1024ull * 1024ull;
			const uint64 AvailableForSmoothedIds = FPlatformMemory::GetStats().AvailablePhysical;
			if (AvailableForSmoothedIds > 0 && AvailableForSmoothedIds < AdditionalRasterBytes)
			{
				OutError = FString::Printf(TEXT("Not enough available memory for the smoothed-ID preview and topology audit: need about %llu MiB plus existing SDF buffers."),
					(AdditionalRasterBytes + 1024ull * 1024ull - 1) / (1024ull * 1024ull));
				return false;
			}
			SmoothedIdBoundaryEdges.SetNumZeroed(GridWidth * GridHeight);
		}
		FString Csv = TEXT("PathID,RegionA,RegionB,PointIndex,U,V\n");
		Csv.Reserve(static_cast<int32>(FMath::Min<int64>(96ll * 1024ll * 1024ll, static_cast<int64>(Segments.Num()) * 4ll * 48ll + 64ll)));
		TArray<uint64> SourceAreaById;
		if (OutSmoothedLocationIds)
		{
			uint32 MaxSourceId = 0;
			for (const uint32 Id : RegionIds) MaxSourceId = FMath::Max(MaxSourceId, Id);
			SourceAreaById.SetNumZeroed(static_cast<int32>(MaxSourceId) + 1);
			for (const uint32 Id : RegionIds) ++SourceAreaById[Id];
		}
		int32 PathId = 0;
		const int32 SmoothIterations = FMath::Clamp(SmoothingIterations, 0, 4);
		const float Radius = FMath::Clamp(BorderRadiusPixels, 0.5f, 8.0f);
		const float Waviness = FMath::Clamp(BorderWaviness, 0.0f, 4.0f);
		int32 NumSDFPaths = 0;
		TArray<FSmoothedSDFPath> SmoothedSDFPaths;
		SmoothedSDFPaths.Reserve(FMath::Max(1024, Segments.Num() / 4));
		FString SmoothedIdsValidationReport;
		FString SmoothedIdsStatistics;
		FString SmoothedIdsAdjacencyChanges;
		bool bFinalSmoothedIdsTopologyValid = false;
		bool bFinalSmoothedIdsCanBeCanonical = false;
		int32 LocalRollbackPasses = 0;
		uint32 LocallyAdjustedPaths = 0;

		int32 PairStart = 0;
		while (PairStart < HalfEdges.Num())
		{
			int32 PairEnd = PairStart + 1;
			while (PairEnd < HalfEdges.Num() && HalfEdges[PairEnd].PairKey == HalfEdges[PairStart].PairKey) ++PairEnd;
			TMap<uint64, TArray<int32>> NodeSegments;
			for (int32 HalfIndex = PairStart; HalfIndex < PairEnd; ++HalfIndex)
			{
				NodeSegments.FindOrAdd(HalfEdges[HalfIndex].NodeKey).Add(HalfEdges[HalfIndex].SegmentIndex);
			}
			auto Trace = [&](const int32 StartSegment, const uint64 StartNode)
			{
				TArray<uint64> NodePath;
				int32 CurrentSegment = StartSegment;
				uint64 CurrentNode = StartNode;
				NodePath.Add(CurrentNode);
				for (int32 Guard = 0; Guard <= Segments.Num(); ++Guard)
				{
					if (Visited[CurrentSegment]) break;
					Visited[CurrentSegment] = 1;
					const FSegment& Segment = Segments[CurrentSegment];
					const uint64 NextNode = Segment.NodeA == CurrentNode ? Segment.NodeB : Segment.NodeA;
					NodePath.Add(NextNode);
					const TArray<int32>* Choices = NodeSegments.Find(NextNode);
					if (!Choices || Choices->Num() != 2) break;
					int32 BestSegment = INDEX_NONE;
					double BestStraightness = -2.0;
					if (Choices)
					{
						const FVector2d Incoming = (NodeToOutput(NextNode, GridWidth, GridHeight, OutputWidth, OutputHeight) - NodeToOutput(CurrentNode, GridWidth, GridHeight, OutputWidth, OutputHeight)).GetSafeNormal();
						for (const int32 Choice : *Choices)
							if (!Visited[Choice] && Choice != CurrentSegment)
							{
								const FSegment& Candidate = Segments[Choice];
								const uint64 CandidateEnd = Candidate.NodeA == NextNode ? Candidate.NodeB : Candidate.NodeA;
								const FVector2d Outgoing = (NodeToOutput(CandidateEnd, GridWidth, GridHeight, OutputWidth, OutputHeight) - NodeToOutput(NextNode, GridWidth, GridHeight, OutputWidth, OutputHeight)).GetSafeNormal();
								const double Straightness = FVector2d::DotProduct(Incoming, Outgoing);
								if (Straightness > BestStraightness) { BestStraightness = Straightness; BestSegment = Choice; }
							}
					}
					if (BestSegment == INDEX_NONE) break;
					CurrentSegment = BestSegment;
					CurrentNode = NextNode;
				}
				return NodePath;
			};

			auto ExportPath = [&](const int32 StartSegment, const uint64 StartNode)
			{
				TArray<uint64> NodePath = Trace(StartSegment, StartNode);
				if (NodePath.Num() < 2) return;
				const uint32 RegionA = static_cast<uint32>(HalfEdges[PairStart].PairKey >> 32);
				const uint32 RegionB = static_cast<uint32>(HalfEdges[PairStart].PairKey & 0xffffffffu);
				TArray<FVector2d> RawPoints;
				RawPoints.Reserve(NodePath.Num());
				constexpr double SplineComputationScale = 4.0;
				for (const uint64 Node : NodePath)
					RawPoints.Add(NodeToOutput(Node, GridWidth, GridHeight, OutputWidth, OutputHeight) * SplineComputationScale);
				// Work in virtual 64K x 32K coordinates (4x in each axis) without
				// allocating a multi-gigabyte dense ID raster. This retains subpixel
				// contour variation while the delivered map and mask stay 16K x 8K.
				TArray<FVector2d> Points = SimplifyPath(RawPoints, 1.5);
				SmoothPath(Points, SmoothIterations);
				for (FVector2d& Point : Points) Point /= SplineComputationScale;
				AddNaturalWaviness(Points, HalfEdges[PairStart].PairKey, Waviness);
				++PathId;
				for (int32 PointIndex = 0; PointIndex < Points.Num(); ++PointIndex)
				{
					const double U = Points[PointIndex].X / FMath::Max(1, OutputWidth - 1);
					const double V = Points[PointIndex].Y / FMath::Max(1, OutputHeight - 1);
					Csv += FString::Printf(TEXT("%d,%u,%u,%d,%.8f,%.8f\n"), PathId, RegionA, RegionB, PointIndex, U, V);
				}
				RasterizeSpline(BorderMask, OutputWidth, OutputHeight, Points, Radius);
				if (RegionA != 0 && RegionB != 0)
				{
					// The SDF derives its own smoothed geometry from the shared raw
					// boundary graph. Mesh-control points and mesh smoothing settings
					// do not feed or modify this path.
					const double SDFToleranceVirtualPx = FMath::Clamp(
						static_cast<double>(SDFSettings.SimplificationTolerancePx), 0.0, 8.0) * SplineComputationScale;
					TArray<FVector2d> SDFPoints = SimplifyPath(RawPoints, SDFToleranceVirtualPx);
					TArray<FVector2d> SDFRawPoints = SDFPoints;
					SmoothPath(SDFPoints, FMath::Clamp(SDFSettings.SmoothingIterations, 0, 4));
					for (FVector2d& Point : SDFPoints) Point /= SplineComputationScale;
					for (FVector2d& Point : SDFRawPoints) Point /= SplineComputationScale;
					AddNaturalWaviness(SDFPoints, HalfEdges[PairStart].PairKey,
						FMath::Clamp(SDFSettings.WavinessPx, 0.0f, 4.0f));
					if (OutSmoothedLocationIds)
					{
						ProtectNarrowSideFromSplineMotion(SDFPoints, SDFRawPoints, RegionIds, SourceAreaById,
							RegionA, RegionB, GridWidth, GridHeight, OutputWidth, OutputHeight);
					}
					FSmoothedSDFPath& StoredPath = SmoothedSDFPaths.AddDefaulted_GetRef();
					StoredPath.RegionA = RegionA;
					StoredPath.RegionB = RegionB;
					StoredPath.RawPoints = MoveTemp(SDFRawPoints);
					StoredPath.CandidatePoints = MoveTemp(SDFPoints);
					++NumSDFPaths;
				}
			};

			// Split at every endpoint and multi-edge junction so smoothing keeps shared nodes fixed.
			for (int32 HalfIndex = PairStart; HalfIndex < PairEnd; ++HalfIndex)
			{
				const FHalfEdge& Half = HalfEdges[HalfIndex];
				const TArray<int32>* Incident = NodeSegments.Find(Half.NodeKey);
				if (!Visited[Half.SegmentIndex] && Incident && Incident->Num() != 2) ExportPath(Half.SegmentIndex, Half.NodeKey);
			}
			for (int32 HalfIndex = PairStart; HalfIndex < PairEnd; ++HalfIndex)
			{
				const FHalfEdge& Half = HalfEdges[HalfIndex];
				if (!Visited[Half.SegmentIndex]) ExportPath(Half.SegmentIndex, Half.NodeKey);
			}
			PairStart = PairEnd;
		}

		auto RebuildSmoothedCurveRasters = [&]()
		{
			SmoothedIdBoundaryEdges.Init(0, GridWidth * GridHeight);
			if (bNeedSDFPathMask) SDFPathMask.Init(0, static_cast<int32>(SDFPathMaskPixelCount));
			ExactSDFSegments.Reset();
			const double ToGridX = static_cast<double>(FMath::Max(1, GridWidth - 1)) / FMath::Max(1, OutputWidth - 1);
			const double ToGridY = static_cast<double>(FMath::Max(1, GridHeight - 1)) / FMath::Max(1, OutputHeight - 1);
			for (FSmoothedSDFPath& Path : SmoothedSDFPaths)
			{
				TArray<FVector2d> CurrentPoints;
				CurrentPoints.SetNumUninitialized(Path.CandidatePoints.Num());
				for (int32 Index = 0; Index < CurrentPoints.Num(); ++Index)
					CurrentPoints[Index] = FMath::Lerp(Path.RawPoints[Index], Path.CandidatePoints[Index], Path.SmoothingFraction);

				TArray<FVector2d> RasterPoints = CurrentPoints;
				for (FVector2d& Point : RasterPoints)
				{
					Point.X *= ToGridX;
					Point.Y *= ToGridY;
				}
				if (SDFSettings.bUseExactSpatialIndex)
					AppendSplineSegments(ExactSDFSegments, RasterPoints, Path.RegionA, Path.RegionB);
				RasterizeSplineAdjacencyBarriers(SmoothedIdBoundaryEdges, GridWidth, GridHeight, RasterPoints);
				if (bNeedSDFPathMask)
				{
					for (FVector2d& Point : CurrentPoints)
					{
						Point.X *= ToGridX * SDFPathMaskScale;
						Point.Y *= ToGridY * SDFPathMaskScale;
					}
					RasterizeSpline(SDFPathMask, GridWidth * SDFPathMaskScale, GridHeight * SDFPathMaskScale, CurrentPoints, 0.5f);
				}
			}
		};

		if (OutSmoothedLocationIds)
		{
			RebuildSmoothedCurveRasters();
			TSet<uint32> ProblemIds;
			// The source distance transform and component anchors are expensive at 16K.
			// Do one targeted raw-geometry rollback pass rather than reanalyzing the
			// entire raster for several global smoothing strengths.
			const int32 MaxRollbackPasses = 1;
			for (int32 Pass = 0; Pass <= MaxRollbackPasses; ++Pass)
			{
				bFinalSmoothedIdsTopologyValid = BuildSmoothedLocationIds(RegionIds, SmoothedIdBoundaryEdges, GridWidth, GridHeight,
					*OutSmoothedLocationIds, SmoothedIdsValidationReport, SmoothedIdsStatistics, SmoothedIdsAdjacencyChanges,
					ProblemIds, bFinalSmoothedIdsCanBeCanonical);
				if (bFinalSmoothedIdsTopologyValid || Pass == MaxRollbackPasses || ProblemIds.IsEmpty()) break;

				bool bAdjustedAnyPath = false;
				for (FSmoothedSDFPath& Path : SmoothedSDFPaths)
				{
					if (!ProblemIds.Contains(Path.RegionA) && !ProblemIds.Contains(Path.RegionB)) continue;
					const float NewFraction = 0.0f;
					if (NewFraction < Path.SmoothingFraction)
					{
						Path.SmoothingFraction = NewFraction;
						++LocallyAdjustedPaths;
						bAdjustedAnyPath = true;
					}
				}
				if (!bAdjustedAnyPath) break;
				++LocalRollbackPasses;
				RebuildSmoothedCurveRasters();
			}
			SmoothedIdsValidationReport += FString::Printf(TEXT("Local rollback passes: %d\nSDF paths restored to raw geometry: %u\n"), LocalRollbackPasses, LocallyAdjustedPaths);
		}
		else
		{
			RebuildSmoothedCurveRasters();
		}

		// Build a coast-only seed mask from the explicit land/water data. The
		// mask is reused after the combined SDF is written to avoid another 512 MiB allocation.
		auto RasterizeCoastlineSeeds = [&](TArray<uint8>& TargetMask, int32& OutCoastSegmentCount)
		{
			OutCoastSegmentCount = 0;
			if (!LandWaterMask) return;
			const int32 SDFWidth = GridWidth * SDFPathMaskScale;
			const int32 SDFHeight = GridHeight * SDFPathMaskScale;
			for (int32 Y = 0; Y < GridHeight; ++Y)
			{
				for (int32 X = 0; X < GridWidth; ++X)
				{
					const int32 Index = Y * GridWidth + X;
					if (X + 1 < GridWidth && ((*LandWaterMask)[Index] != 0) != ((*LandWaterMask)[Index + 1] != 0))
					{
						RasterizeSegment(TargetMask, SDFWidth, SDFHeight,
							FVector2d(2 * X + 1, FMath::Max(0, 2 * Y - 1)),
							FVector2d(2 * X + 1, FMath::Min(2 * (GridHeight - 1), 2 * Y + 1)), 0.5f);
						++OutCoastSegmentCount;
					}
					if (Y + 1 < GridHeight && ((*LandWaterMask)[Index] != 0) != ((*LandWaterMask)[Index + GridWidth] != 0))
					{
						RasterizeSegment(TargetMask, SDFWidth, SDFHeight,
							FVector2d(FMath::Max(0, 2 * X - 1), 2 * Y + 1),
							FVector2d(FMath::Min(2 * (GridWidth - 1), 2 * X + 1), 2 * Y + 1), 0.5f);
						++OutCoastSegmentCount;
					}
				}
				// The map wraps horizontally. The left/right raster edges are
				// neighbors, so classify and seed a coast crossing at that seam too.
				const int32 LastColumnIndex = Y * GridWidth + (GridWidth - 1);
				if (((*LandWaterMask)[Y * GridWidth] != 0) != ((*LandWaterMask)[LastColumnIndex] != 0))
				{
					RasterizeSegment(TargetMask, SDFWidth, SDFHeight,
						FVector2d(0.0, FMath::Max(0, 2 * Y - 1)),
						FVector2d(0.0, FMath::Min(2 * (GridHeight - 1), 2 * Y + 1)), 0.5f);
					++OutCoastSegmentCount;
				}
			}
		};

		// The main texture preserves its current combined appearance when requested.
		int32 CoastSegmentCount = 0;
		if (SDFSettings.bUseExactSpatialIndex && OutSmoothedLocationIds)
		{
			// The path graph is open at the cylindrical seam. Add the exact seam
			// transition as a periodic line so the exact SDF matches the EDT fallback.
			for (int32 Y = 0; Y < GridHeight; ++Y)
			{
				const uint32 First = RegionIds[Y * GridWidth];
				const uint32 Last = RegionIds[Y * GridWidth + GridWidth - 1];
				if (First != Last && First != 0 && Last != 0)
					ExactSDFSegments.Add({ 0.0, FMath::Max(0.0, Y - 0.5), 0.0, FMath::Min(static_cast<double>(GridHeight - 1), Y + 0.5), First, Last });
			}
			if (SDFSettings.bIncludeZeroBoundaries && LandWaterMask)
			{
				for (int32 Y = 0; Y < GridHeight; ++Y)
				{
					for (int32 X = 0; X < GridWidth; ++X)
					{
						const int32 Index = Y * GridWidth + X;
						if (X + 1 < GridWidth && ((*LandWaterMask)[Index] != 0) != ((*LandWaterMask)[Index + 1] != 0))
							ExactSDFSegments.Add({ X + 0.5, FMath::Max(0.0, Y - 0.5), X + 0.5, FMath::Min(static_cast<double>(GridHeight - 1), Y + 0.5), 0, 0 });
						if (Y + 1 < GridHeight && ((*LandWaterMask)[Index] != 0) != ((*LandWaterMask)[Index + GridWidth] != 0))
							ExactSDFSegments.Add({ FMath::Max(0.0, X - 0.5), Y + 0.5, FMath::Min(static_cast<double>(GridWidth - 1), X + 0.5), Y + 0.5, 0, 0 });
					}
					const int32 LastColumnIndex = Y * GridWidth + GridWidth - 1;
					if (((*LandWaterMask)[Y * GridWidth] != 0) != ((*LandWaterMask)[LastColumnIndex] != 0))
						ExactSDFSegments.Add({ 0.0, FMath::Max(0.0, Y - 0.5), 0.0, FMath::Min(static_cast<double>(GridHeight - 1), Y + 0.5), 0, 0 });
				}
			}
		}
		if (SDFSettings.bIncludeZeroBoundaries && LandWaterMask)
		{
			RasterizeCoastlineSeeds(SDFPathMask, CoastSegmentCount);
			NumSDFPaths += CoastSegmentCount;
		}

		IFileManager::Get().MakeDirectory(*FPaths::GetPath(PathsCsvPath), true);
		if (!FFileHelper::SaveStringToFile(Csv, *PathsCsvPath, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM))
		{
			OutError = FString::Printf(TEXT("Could not save vector border paths: %s"), *PathsCsvPath);
			return false;
		}
		if (!SaveMask(MaskPath, BorderMask, OutputWidth, OutputHeight, OutError)) return false;
		if (LandWaterMask)
		{
			const FString LandWaterMaskPath = FPaths::Combine(FPaths::GetPath(SDFPath), TEXT("LandWaterMask.png"));
			if (!SaveMask(LandWaterMaskPath, *LandWaterMask, GridWidth, GridHeight, OutError)) return false;
		}
		if (!BuildLocationBorderSDF(RegionIds, GridWidth, GridHeight, SDFPath, SDFSettings, OutError,
			bNeedSDFPathMask && NumSDFPaths > 0 ? &SDFPathMask : nullptr, SDFPathMaskScale,
			TEXT("LocationBoundarySDF"), TEXT("final approved smoothed curves"),
			ExactSDFSegments.IsEmpty() ? nullptr : &ExactSDFSegments, true)) return false;
		if (!SDFSettings.bUseExactSpatialIndex)
			IFileManager::Get().Delete(*FPaths::Combine(FPaths::GetPath(SDFPath), TEXT("LocationBorderAdjacentIds.png")), false, true);

		// Optional independent coast field for materials that need a separate coast style.
		// This is generated only when the explicit-coast option is enabled and never feeds mesh data.
		const FString CoastlineSDFPath = FPaths::Combine(FPaths::GetPath(SDFPath), TEXT("CoastlineSDF.png"));
		IFileManager::Get().Delete(*CoastlineSDFPath, false, true);
		if (SDFSettings.bIncludeZeroBoundaries && LandWaterMask && CoastSegmentCount > 0)
		{
			SDFPathMask.Init(0, static_cast<int32>(SDFPathMaskPixelCount));
			int32 CoastOnlySegmentCount = 0;
			RasterizeCoastlineSeeds(SDFPathMask, CoastOnlySegmentCount);
			FLocationBoundarySDFSettings CoastSDFSettings = SDFSettings;
			CoastSDFSettings.bIncludeZeroBoundaries = true;
			CoastSDFSettings.SimplificationTolerancePx = 0.0f;
			CoastSDFSettings.SmoothingIterations = 0;
			CoastSDFSettings.WavinessPx = 0.0f;
			if (CoastOnlySegmentCount > 0 && !BuildLocationBorderSDF(RegionIds, GridWidth, GridHeight, CoastlineSDFPath, CoastSDFSettings, OutError,
				&SDFPathMask, SDFPathMaskScale, TEXT("CoastlineSDF"), TEXT("explicit LandWaterMask coastline edges"))) return false;
		}
		if (OutSmoothedLocationIds)
		{
			const FString ValidationPath = FPaths::Combine(FPaths::GetPath(SDFPath), TEXT("SmoothedLocationsID_validation.txt"));
			const FString StatisticsPath = FPaths::Combine(FPaths::GetPath(SDFPath), TEXT("SmoothedLocationsID_statistics.csv"));
			const FString AdjacencyChangesPath = FPaths::Combine(FPaths::GetPath(SDFPath), TEXT("SmoothedLocationsID_adjacency_changes.csv"));
			if (!FFileHelper::SaveStringToFile(SmoothedIdsValidationReport, *ValidationPath, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM))
			{
				OutError = FString::Printf(TEXT("Could not save SmoothedLocationsID topology report: %s"), *ValidationPath);
				return false;
			}
			if (!FFileHelper::SaveStringToFile(SmoothedIdsStatistics, *StatisticsPath, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM))
			{
				OutError = FString::Printf(TEXT("Could not save SmoothedLocationsID statistics: %s"), *StatisticsPath);
				return false;
			}
			if (!FFileHelper::SaveStringToFile(SmoothedIdsAdjacencyChanges, *AdjacencyChangesPath, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM))
			{
				OutError = FString::Printf(TEXT("Could not save SmoothedLocationsID adjacency changes: %s"), *AdjacencyChangesPath);
				return false;
			}
			if (OutSmoothedIdsTopologyValid) *OutSmoothedIdsTopologyValid = bFinalSmoothedIdsTopologyValid;
			if (OutSmoothedIdsCanBeCanonical) *OutSmoothedIdsCanBeCanonical = bFinalSmoothedIdsCanBeCanonical;
			UE_LOG(LogTemp, Display, TEXT("SmoothedLocationsID preview: strict topology %s; canonical map eligibility %s; report: %s"),
				bFinalSmoothedIdsTopologyValid ? TEXT("passed") : TEXT("changed"),
				bFinalSmoothedIdsCanBeCanonical ? TEXT("yes") : TEXT("no"), *ValidationPath);
		}
		return true;
	}

	bool BuildStateBorderSDF8K(
		const TArray<uint32>& LocationIds,
		const int32 SourceWidth,
		const int32 SourceHeight,
		const TArray<int32>& StateByLocation,
		const FString& LocationBorderPathsCsvPath,
		const FString& Output8KPath,
		const float MaxDistancePx,
		const FString& Output4KPath,
		FString& OutError)
	{
		OutError.Reset();
		if (SourceWidth != 16384 || SourceHeight != 8192 || LocationIds.Num() != SourceWidth * SourceHeight)
		{
			OutError = TEXT("The 8K state-border SDF requires a canonical 16384x8192 LocationID raster.");
			return false;
		}
		if (StateByLocation.Num() < 2)
		{
			OutError = TEXT("Generate World Hierarchy first; no location-to-state ownership table is available.");
			return false;
		}

		auto BuildStateRaster = [&LocationIds, &StateByLocation, SourceWidth, SourceHeight](const int32 Downsample,
			TArray<uint32>& OutRaster, int32& OutWidth, int32& OutHeight)
		{
			OutWidth = SourceWidth / Downsample;
			OutHeight = SourceHeight / Downsample;
			OutRaster.SetNumUninitialized(OutWidth * OutHeight);
			ParallelFor(OutHeight, [&LocationIds, &StateByLocation, &OutRaster, SourceWidth, OutWidth, Downsample](const int32 YOut)
			{
				for (int32 XOut = 0; XOut < OutWidth; ++XOut)
				{
					uint32 CandidateValues[16] = {};
					uint8 CandidateCounts[16] = {};
					int32 CandidateNum = 0;
					uint32 CenterValue = 0;
					for (int32 DY = 0; DY < Downsample; ++DY)
					{
						for (int32 DX = 0; DX < Downsample; ++DX)
						{
							const int32 SourceX = XOut * Downsample + DX;
							const int32 SourceY = YOut * Downsample + DY;
							const uint32 LocationID = LocationIds[SourceY * SourceWidth + SourceX];
							uint32 Value = 0;
							if (LocationID > 0)
							{
								const int32 StateID = StateByLocation.IsValidIndex(static_cast<int32>(LocationID))
									? FMath::Max(0, StateByLocation[LocationID]) : 0;
								Value = static_cast<uint32>(StateID) + 1u;
							}
							if (DX == Downsample / 2 && DY == Downsample / 2) CenterValue = Value;

							int32 CandidateIndex = 0;
							while (CandidateIndex < CandidateNum && CandidateValues[CandidateIndex] != Value) ++CandidateIndex;
							if (CandidateIndex == CandidateNum)
							{
								CandidateValues[CandidateNum] = Value;
								CandidateCounts[CandidateNum] = 0;
								++CandidateNum;
							}
							++CandidateCounts[CandidateIndex];
						}
					}

					uint32 BestValue = 0;
					int32 BestCount = -1;
					for (int32 CandidateIndex = 0; CandidateIndex < CandidateNum; ++CandidateIndex)
					{
						const int32 Count = CandidateCounts[CandidateIndex];
						const uint32 Value = CandidateValues[CandidateIndex];
						if (Count > BestCount || (Count == BestCount && Value == CenterValue) ||
							(Count == BestCount && BestValue != CenterValue && Value < BestValue))
						{
							BestValue = Value;
							BestCount = Count;
						}
					}
					OutRaster[YOut * OutWidth + XOut] = BestValue;
				}
			});
		};

		int32 OutputWidth8K = 0, OutputHeight8K = 0;
		TArray<uint32> StateRaster8K;
		BuildStateRaster(2, StateRaster8K, OutputWidth8K, OutputHeight8K);
		TArray<uint32> StateRaster4K;
		int32 OutputWidth4K = 0, OutputHeight4K = 0;
		BuildStateRaster(4, StateRaster4K, OutputWidth4K, OutputHeight4K);
		const int32 OutputWidth = OutputWidth8K;
		const int32 OutputHeight = OutputHeight8K;

		FString PathsCsv;
		if (!FFileHelper::LoadFileToString(PathsCsv, *LocationBorderPathsCsvPath))
		{
			OutError = FString::Printf(TEXT("Could not load the exact location-border paths used by the border meshes: %s"), *LocationBorderPathsCsvPath);
			return false;
		}

		TArray<FExactSDFSegment> StateBoundarySegments;
		TArray<FVector2d> PathPoints;
		int32 CurrentPathID = INDEX_NONE;
		uint32 CurrentLocationA = 0;
		uint32 CurrentLocationB = 0;
		int32 SelectedPathCount = 0;
		auto FlushPath = [&]()
		{
			if (CurrentPathID == INDEX_NONE || PathPoints.Num() < 2 || CurrentLocationA == 0 || CurrentLocationB == 0 ||
				!StateByLocation.IsValidIndex(static_cast<int32>(CurrentLocationA)) ||
				!StateByLocation.IsValidIndex(static_cast<int32>(CurrentLocationB)) ||
				StateByLocation[CurrentLocationA] == StateByLocation[CurrentLocationB])
			{
				PathPoints.Reset();
				return;
			}

			for (FVector2d& Point : PathPoints)
			{
				Point.X *= OutputWidth - 1;
				Point.Y *= OutputHeight - 1;
			}
			AppendSplineSegments(StateBoundarySegments, PathPoints, CurrentLocationA, CurrentLocationB);
			++SelectedPathCount;
			PathPoints.Reset();
		};

		const TCHAR* Cursor = *PathsCsv;
		while (*Cursor && *Cursor != TEXT('\n')) ++Cursor;
		if (*Cursor == TEXT('\n')) ++Cursor;
		auto ReadField = [&Cursor](double& OutValue)
		{
			while (*Cursor == TEXT(' ') || *Cursor == TEXT('\t')) ++Cursor;
			if (!*Cursor || *Cursor == TEXT('\n') || *Cursor == TEXT('\r')) return false;
			OutValue = FCString::Atod(Cursor);
			while (*Cursor && *Cursor != TEXT(',') && *Cursor != TEXT('\n') && *Cursor != TEXT('\r')) ++Cursor;
			if (*Cursor == TEXT(',')) ++Cursor;
			return true;
		};
		while (*Cursor)
		{
			while (*Cursor == TEXT('\r') || *Cursor == TEXT('\n')) ++Cursor;
			if (!*Cursor) break;
			double Fields[6] = {};
			bool bValidRow = true;
			for (double& Field : Fields)
			{
				if (!ReadField(Field)) { bValidRow = false; break; }
			}
			if (!bValidRow)
			{
				while (*Cursor && *Cursor != TEXT('\n')) ++Cursor;
				continue;
			}

			const int32 PathID = FMath::RoundToInt(Fields[0]);
			const uint32 LocationA = static_cast<uint32>(FMath::Max(0.0, Fields[1]));
			const uint32 LocationB = static_cast<uint32>(FMath::Max(0.0, Fields[2]));
			if (PathID != CurrentPathID)
			{
				FlushPath();
				CurrentPathID = PathID;
				CurrentLocationA = LocationA;
				CurrentLocationB = LocationB;
			}
			PathPoints.Add(FVector2d(Fields[4], Fields[5]));
			while (*Cursor && *Cursor != TEXT('\n')) ++Cursor;
		}
		FlushPath();

		if (StateBoundarySegments.IsEmpty())
		{
			OutError = TEXT("No country-border spline paths were found in the location border CSV. Regenerate location paths and hierarchy first.");
			return false;
		}

		FLocationBoundarySDFSettings Settings;
		Settings.MaxDistancePx = FMath::Clamp(MaxDistancePx, 1.0f, 512.0f);
		Settings.TileSize = 1024;
		Settings.HaloExtraPx = 2;
		Settings.bIncludeZeroBoundaries = false;
		Settings.bUseExactSpatialIndex = true;
		Settings.bDryRun = false;
		UE_LOG(LogTemp, Display, TEXT("Building 8K state SDF from %d exact location-mesh spline paths (%d curve segments)."),
			SelectedPathCount, StateBoundarySegments.Num());
		if (!BuildLocationBorderSDF(StateRaster8K, OutputWidth8K, OutputHeight8K, Output8KPath, Settings, OutError,
			nullptr, 1, TEXT("StateBorderSDF8K"), TEXT("exact Catmull-Rom curves from LocationBorderPaths filtered by state ownership"),
			&StateBoundarySegments, false))
		{
			return false;
		}

		// Reuse the exact same curve segments for the 4K comparison. Transforming
		// their coordinates preserves each centerline; only texel distances halve.
		const double To4K = static_cast<double>(OutputWidth4K - 1) / FMath::Max(1, OutputWidth8K - 1);
		const double To4KY = static_cast<double>(OutputHeight4K - 1) / FMath::Max(1, OutputHeight8K - 1);
		for (FExactSDFSegment& Segment : StateBoundarySegments)
		{
			Segment.Ax *= To4K;
			Segment.Bx *= To4K;
			Segment.Ay *= To4KY;
			Segment.By *= To4KY;
		}
		Settings.MaxDistancePx = FMath::Clamp(MaxDistancePx * 0.5f, 0.5f, 256.0f);
		UE_LOG(LogTemp, Display, TEXT("Building 4K state SDF from the same %d curve segments; max distance %.2f texels."),
			StateBoundarySegments.Num(), Settings.MaxDistancePx);
		return BuildLocationBorderSDF(StateRaster4K, OutputWidth4K, OutputHeight4K, Output4KPath, Settings, OutError,
			nullptr, 1, TEXT("StateBorderSDF4K"), TEXT("same exact Catmull-Rom location-mesh curves as 8K, scaled to 4K"),
			&StateBoundarySegments, false);
	}
}

#if WITH_DEV_AUTOMATION_TESTS
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FLocationBoundarySDFTiledTest,
	"Yomi.WorldMap.LocationBoundarySDF.Tiled16Bit",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FLocationBoundarySDFTiledTest::RunTest(const FString& Parameters)
{
	using namespace WorldBorderPipeline;
	constexpr int32 Width = 512;
	constexpr int32 Height = 512;
	FLocationBoundarySDFSettings Settings;
	Settings.MaxDistancePx = 8.0f;
	Settings.TileSize = 256;
	Settings.HaloExtraPx = 2;

	auto GenerateAndRead = [this, &Settings, Width, Height](const TArray<uint32>& Ids, const FString& CaseName, TArray<uint16>& OutValues)
	{
		const FString BasePath = FPaths::Combine(FPaths::ProjectIntermediateDir(), TEXT("WorldBorderSDFTests"), CaseName);
		FString Error;
		if (!BuildLocationBorderSDF(Ids, Width, Height, BasePath + TEXT(".png"), Settings, Error))
		{
			AddError(FString::Printf(TEXT("SDF generation failed for %s: %s"), *CaseName, *Error));
			return false;
		}
		TArray64<uint8> Compressed;
		if (!FFileHelper::LoadFileToArray(Compressed, *(BasePath + TEXT(".png"))))
		{
			AddError(FString::Printf(TEXT("Could not read generated PNG for %s"), *CaseName));
			return false;
		}
		IImageWrapperModule& Module = FModuleManager::LoadModuleChecked<IImageWrapperModule>(TEXT("ImageWrapper"));
		TSharedPtr<IImageWrapper> Wrapper = Module.CreateImageWrapper(EImageFormat::PNG);
		if (!Wrapper.IsValid() || !Wrapper->SetCompressed(Compressed.GetData(), Compressed.Num()) ||
			Wrapper->GetWidth() != Width || Wrapper->GetHeight() != Height || Wrapper->GetBitDepth() != 16 || Wrapper->GetFormat() != ERGBFormat::Gray)
		{
			AddError(FString::Printf(TEXT("Output for %s is not 512x512 16-bit grayscale PNG"), *CaseName));
			return false;
		}
		TArray64<uint8> Raw;
		if (!Wrapper->GetRaw(ERGBFormat::Gray, 16, Raw) || Raw.Num() != static_cast<int64>(Width) * Height * sizeof(uint16))
		{
			AddError(FString::Printf(TEXT("Could not decode 16-bit grayscale output for %s"), *CaseName));
			return false;
		}
		OutValues.SetNumUninitialized(Width * Height);
		FMemory::Memcpy(OutValues.GetData(), Raw.GetData(), Raw.Num());
		IFileManager::Get().Delete(*(BasePath + TEXT(".png")), false, true);
		return true;
	};
	auto Decode = [&Settings, Width](const TArray<uint16>& Values, const int32 X, const int32 Y)
	{
		return static_cast<float>(Values[Y * Width + X]) / 65535.0f * Settings.MaxDistancePx;
	};
	auto ExpectDistance = [this, &Decode](const TArray<uint16>& Values, const int32 X, const int32 Y, const float Expected, const TCHAR* Label)
	{
		const float Actual = Decode(Values, X, Y);
		TestTrue(Label, FMath::Abs(Actual - Expected) <= 0.02f);
	};

	TArray<uint32> Vertical;
	Vertical.Init(1, Width * Height);
	for (int32 Y = 0; Y < Height; ++Y)
		for (int32 X = 249; X < Width; ++X) Vertical[Y * Width + X] = 2;
	// A lone last-column region tests the cylindrical X seam without making x=0
	// a boundary in the non-wrapped image.
	for (int32 Y = 0; Y < Height; ++Y) Vertical[Y * Width + Width - 1] = 3;
	TArray<uint16> VerticalSDF;
	if (!GenerateAndRead(Vertical, TEXT("Vertical"), VerticalSDF)) return false;
	ExpectDistance(VerticalSDF, 249, 100, 0.0f, TEXT("Vertical boundary pixel is zero"));
	ExpectDistance(VerticalSDF, 255, 100, 5.5f, TEXT("Distance across tile seam is exact"));
	ExpectDistance(VerticalSDF, 0, 100, 0.0f, TEXT("Horizontal world seam is wrapped"));

	TArray<uint32> Horizontal;
	Horizontal.Init(1, Width * Height);
	for (int32 Y = 300; Y < Height; ++Y)
		for (int32 X = 0; X < Width; ++X) Horizontal[Y * Width + X] = 2;
	TArray<uint16> HorizontalSDF;
	if (!GenerateAndRead(Horizontal, TEXT("Horizontal"), HorizontalSDF)) return false;
	ExpectDistance(HorizontalSDF, 100, 305, 4.5f, TEXT("Horizontal Euclidean distance matches expected value"));

	TArray<uint32> Diagonal;
	Diagonal.SetNumUninitialized(Width * Height);
	for (int32 Y = 0; Y < Height; ++Y)
		for (int32 X = 0; X < Width; ++X) Diagonal[Y * Width + X] = X >= Y ? 2 : 1;
	TArray<uint16> DiagonalSDF;
	if (!GenerateAndRead(Diagonal, TEXT("Diagonal"), DiagonalSDF)) return false;
	ExpectDistance(DiagonalSDF, 100, 100, 0.0f, TEXT("Diagonal 4-connected interface is seeded"));

	TArray<uint32> Island;
	Island.Init(1, Width * Height);
	for (int32 Y = 250; Y < 260; ++Y)
		for (int32 X = 250; X < 260; ++X) Island[Y * Width + X] = 2;
	TArray<uint16> IslandSDF;
	if (!GenerateAndRead(Island, TEXT("Island"), IslandSDF)) return false;
	ExpectDistance(IslandSDF, 250, 255, 0.0f, TEXT("Enclosed region boundaries are included"));
	ExpectDistance(IslandSDF, 255, 255, 3.5f, TEXT("Distance inside rectangular island matches EDT"));

	TArray<uint32> Narrow;
	Narrow.Init(1, Width * Height);
	for (int32 Y = 0; Y < Height; ++Y)
	{
		Narrow[Y * Width + 300] = 65534;
		Narrow[Y * Width + 301] = 65535;
	}
	TArray<uint16> NarrowSDF;
	if (!GenerateAndRead(Narrow, TEXT("NarrowHighIDs"), NarrowSDF)) return false;
	ExpectDistance(NarrowSDF, 300, 100, 0.0f, TEXT("Narrow regions and high uint16 IDs remain exact"));
	ExpectDistance(NarrowSDF, 303, 100, 0.5f, TEXT("Narrow-region distance is Euclidean and half-pixel corrected"));

	TArray<uint32> WaterEdge;
	WaterEdge.Init(1, Width * Height);
	for (int32 Y = 0; Y < Height; ++Y)
		for (int32 X = 100; X < 110; ++X) WaterEdge[Y * Width + X] = 0;
	Settings.bIncludeZeroBoundaries = false;
	TArray<uint16> WaterExcluded;
	if (!GenerateAndRead(WaterEdge, TEXT("WaterExcluded"), WaterExcluded)) return false;
	ExpectDistance(WaterExcluded, 100, 100, Settings.MaxDistancePx, TEXT("Water boundaries excluded by default"));
	Settings.bIncludeZeroBoundaries = true;
	TArray<uint16> WaterIncluded;
	if (!GenerateAndRead(WaterEdge, TEXT("WaterIncluded"), WaterIncluded)) return false;
	ExpectDistance(WaterIncluded, 100, 100, 0.0f, TEXT("Optional water boundary inclusion works"));
	for (const TCHAR* FileName : { TEXT("LocationBoundarySDF_id_statistics.csv"), TEXT("LocationBoundarySDF_adjacency_pairs.csv"), TEXT("LocationBoundarySDF_audit_report.txt"), TEXT("LocationBoundarySDF_metadata.json") })
		IFileManager::Get().Delete(*FPaths::Combine(FPaths::ProjectIntermediateDir(), TEXT("WorldBorderSDFTests"), FileName), false, true);
	return true;
}
#endif
