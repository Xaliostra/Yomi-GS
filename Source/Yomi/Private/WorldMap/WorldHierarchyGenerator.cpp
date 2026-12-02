#include "WorldMap/WorldHierarchyGenerator.h"

#include "HAL/FileManager.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "WorldMap/WorldLocationProfile.h"

#include <queue>

namespace WorldHierarchyGenerator
{
	namespace
	{
		struct FNode
		{
			int32 ID = 0;
			double U = 0.0;
			double V = 0.0;
			int64 Area = 0;
			double Population = 0.0;
			TArray<int32> Neighbors;
		};

		struct FFrontierNode
		{
			double Priority = 0.0;
			double Distance = 0.0;
			int32 Node = INDEX_NONE;
			int32 Group = INDEX_NONE;
			uint32 TieBreak = 0;
		};

		struct FFrontierCompare
		{
			bool operator()(const FFrontierNode& A, const FFrontierNode& B) const
			{
				if (!FMath::IsNearlyEqual(A.Priority, B.Priority)) return A.Priority > B.Priority;
				return A.TieBreak > B.TieBreak;
			}
		};

		struct FGroupStats
		{
			int64 Area = 0;
			int32 Count = 0;
			double SumU = 0.0;
			double SumV = 0.0;
			TArray<int32> Members;
			TSet<int32> Neighbors;
		};

		static bool ReadPopulationEstimates(const FString& Path, TArray<double>& OutPopulationByID)
		{
			FString Csv;
			if (!FFileHelper::LoadFileToString(Csv, *Path)) return false;
			TArray<FString> Lines;
			Csv.ParseIntoArrayLines(Lines, false);
			if (Lines.IsEmpty()) return false;
			TArray<FString> Header;
			Lines[0].ParseIntoArray(Header, TEXT(","), false);
			int32 IDColumn = INDEX_NONE;
			int32 PopulationColumn = INDEX_NONE;
			for (int32 Index = 0; Index < Header.Num(); ++Index)
			{
				if (Header[Index] == TEXT("ID")) IDColumn = Index;
				else if (Header[Index] == TEXT("EstimatedPopulation_Preindustrial")) PopulationColumn = Index;
			}
			if (IDColumn < 0 || PopulationColumn < 0) return false;
			for (int32 LineIndex = 1; LineIndex < Lines.Num(); ++LineIndex)
			{
				TArray<FString> Fields;
				Lines[LineIndex].ParseIntoArray(Fields, TEXT(","), false);
				if (!Fields.IsValidIndex(IDColumn) || !Fields.IsValidIndex(PopulationColumn)) continue;
				const int32 ID = FCString::Atoi(*Fields[IDColumn]);
				if (ID > 0 && OutPopulationByID.IsValidIndex(ID))
					OutPopulationByID[ID] = FMath::Max(0.0, FCString::Atod(*Fields[PopulationColumn]));
			}
			return true;
		}

		static int32 SelectPopulationWeightedLocation(const TArray<int32>& MemberIDs, const TArray<FNode>& Locations, FRandomStream& Random)
		{
			double TotalWeight = 0.0;
			for (const int32 LocationID : MemberIDs)
			{
				if (Locations.IsValidIndex(LocationID - 1)) TotalWeight += FMath::Sqrt(FMath::Max(0.0, Locations[LocationID - 1].Population)) + 1.0;
			}
			if (TotalWeight <= 0.0 || MemberIDs.IsEmpty()) return INDEX_NONE;
			double Roll = Random.FRand() * TotalWeight;
			for (const int32 LocationID : MemberIDs)
			{
				if (!Locations.IsValidIndex(LocationID - 1)) continue;
				Roll -= FMath::Sqrt(FMath::Max(0.0, Locations[LocationID - 1].Population)) + 1.0;
				if (Roll <= 0.0) return LocationID;
			}
			return MemberIDs.Last();
		}

		static bool ReadLocations(const FString& Path, TArray<FNode>& OutNodes, FString& OutError)
		{
			FString Csv;
			if (!FFileHelper::LoadFileToString(Csv, *Path))
			{
				OutError = FString::Printf(TEXT("Could not load locations CSV: %s"), *Path);
				return false;
			}
			TArray<FString> Lines;
			Csv.ParseIntoArrayLines(Lines, false);
			int32 MaxID = 0;
			for (int32 LineIndex = 1; LineIndex < Lines.Num(); ++LineIndex)
			{
				TArray<FString> Fields;
				Lines[LineIndex].ParseIntoArray(Fields, TEXT(","), false);
				if (Fields.Num() < 9) continue;
				MaxID = FMath::Max(MaxID, FCString::Atoi(*Fields[0]));
			}
			if (MaxID <= 0)
			{
				OutError = TEXT("Locations CSV contains no valid location rows.");
				return false;
			}

			OutNodes.SetNum(MaxID);
			TArray<bool> Seen;
			Seen.Init(false, MaxID);
			for (int32 LineIndex = 1; LineIndex < Lines.Num(); ++LineIndex)
			{
				TArray<FString> Fields;
				Lines[LineIndex].ParseIntoArray(Fields, TEXT(","), false);
				if (Fields.Num() < 9) continue;
				const int32 ID = FCString::Atoi(*Fields[0]);
				if (ID < 1 || ID > MaxID) continue;
				FNode& Node = OutNodes[ID - 1];
				Node.ID = ID;
				Node.U = FCString::Atod(*Fields[2]);
				Node.V = FCString::Atod(*Fields[3]);
				Node.Area = FMath::Max<int64>(1, FCString::Atoi64(*Fields[6]));
				Seen[ID - 1] = true;
				TArray<FString> NeighborFields;
				Fields[8].ParseIntoArray(NeighborFields, TEXT(";"), true);
				for (const FString& NeighborField : NeighborFields)
				{
					const int32 NeighborID = FCString::Atoi(*NeighborField);
					if (NeighborID > 0 && NeighborID <= MaxID && NeighborID != ID)
						Node.Neighbors.AddUnique(NeighborID - 1);
				}
			}
			for (int32 Index = 0; Index < Seen.Num(); ++Index)
			{
				if (!Seen[Index])
				{
					OutError = FString::Printf(TEXT("Locations CSV has a missing ID %d; regenerate locations first."), Index + 1);
					return false;
				}
			}
			return true;
		}

		static void FindComponents(const TArray<FNode>& Nodes, TArray<TArray<int32>>& OutComponents)
		{
			TArray<bool> Visited;
			Visited.Init(false, Nodes.Num());
			TArray<int32> Queue;
			for (int32 Start = 0; Start < Nodes.Num(); ++Start)
			{
				if (Visited[Start]) continue;
				OutComponents.AddDefaulted();
				TArray<int32>& Component = OutComponents.Last();
				Queue.Reset();
				Queue.Add(Start);
				Visited[Start] = true;
				for (int32 ReadIndex = 0; ReadIndex < Queue.Num(); ++ReadIndex)
				{
					const int32 Current = Queue[ReadIndex];
					Component.Add(Current);
					for (const int32 Neighbor : Nodes[Current].Neighbors)
					{
						if (Nodes.IsValidIndex(Neighbor) && !Visited[Neighbor])
						{
							Visited[Neighbor] = true;
							Queue.Add(Neighbor);
						}
					}
				}
			}
		}

		static int64 GetBalanceWeight(const FNode& Node, const bool bBalanceByArea)
		{
			return bBalanceByArea ? FMath::Max<int64>(1, Node.Area) : 1;
		}

		static void AllocateGroups(const TArray<TArray<int32>>& Components, const TArray<FNode>& Nodes, const int32 GroupCount, const bool bBalanceByArea, TArray<int32>& OutGroupsPerComponent)
		{
			OutGroupsPerComponent.Init(1, Components.Num());
			int32 Remaining = GroupCount - Components.Num();
			if (Remaining <= 0) return;
			TArray<int64> ComponentAreas;
			int64 TotalArea = 0;
			for (const TArray<int32>& Component : Components)
			{
				int64 Area = 0;
				for (const int32 Index : Component) Area += GetBalanceWeight(Nodes[Index], bBalanceByArea);
				ComponentAreas.Add(Area);
				TotalArea += Area;
			}
			TArray<double> Remainders;
			Remainders.SetNumZeroed(Components.Num());
			int32 Allocated = 0;
			for (int32 Index = 0; Index < Components.Num(); ++Index)
			{
				const double Exact = static_cast<double>(Remaining) * ComponentAreas[Index] / FMath::Max<int64>(1, TotalArea);
				const int32 Add = FMath::FloorToInt(Exact);
				OutGroupsPerComponent[Index] += Add;
				Remainders[Index] = Exact - Add;
				Allocated += Add;
			}
			Remaining -= Allocated;
			while (Remaining-- > 0)
			{
				int32 Best = 0;
				for (int32 Index = 1; Index < Remainders.Num(); ++Index)
					if (Remainders[Index] > Remainders[Best]) Best = Index;
				++OutGroupsPerComponent[Best];
				Remainders[Best] = -1.0;
			}
		}

		static void PickSpreadSeeds(const TArray<int32>& Component, const int32 Count, const TArray<FNode>& Nodes, FRandomStream& Random, TArray<int32>& OutSeeds)
		{
			OutSeeds.Reset();
			if (Component.IsEmpty() || Count <= 0) return;
			OutSeeds.Add(Component[Random.RandRange(0, Component.Num() - 1)]);
			TSet<int32> Selected;
			Selected.Add(OutSeeds[0]);
			while (OutSeeds.Num() < Count)
			{
				int32 BestCandidate = INDEX_NONE;
				double BestDistance = -1.0;
				for (int32 Try = 0; Try < 12; ++Try)
				{
					const int32 Candidate = Component[Random.RandRange(0, Component.Num() - 1)];
					if (Selected.Contains(Candidate)) continue;
					double Nearest = TNumericLimits<double>::Max();
					for (const int32 SeedIndex : OutSeeds)
					{
						const double DX = (Nodes[Candidate].U - Nodes[SeedIndex].U) * 2.0;
						const double DY = Nodes[Candidate].V - Nodes[SeedIndex].V;
						Nearest = FMath::Min(Nearest, DX * DX + DY * DY);
					}
					if (Nearest > BestDistance) { BestDistance = Nearest; BestCandidate = Candidate; }
				}
				if (BestCandidate == INDEX_NONE)
				{
					for (const int32 Candidate : Component)
						if (!Selected.Contains(Candidate)) { BestCandidate = Candidate; break; }
				}
				if (BestCandidate == INDEX_NONE) break;
				Selected.Add(BestCandidate);
				OutSeeds.Add(BestCandidate);
			}
		}

		static bool BuildConnectedPartition(const TArray<FNode>& Nodes, const int32 RequestedGroups, const int32 Seed, const bool bBalanceByArea, TArray<int32>& OutAssignment, FString& OutError)
		{
			if (Nodes.IsEmpty()) { OutError = TEXT("Cannot partition an empty node set."); return false; }
			TArray<TArray<int32>> Components;
			FindComponents(Nodes, Components);
			const int32 GroupCount = FMath::Clamp(RequestedGroups, Components.Num(), Nodes.Num());
			TArray<int32> GroupsPerComponent;
			AllocateGroups(Components, Nodes, GroupCount, bBalanceByArea, GroupsPerComponent);
			OutAssignment.Init(0, Nodes.Num());
			FRandomStream Random(Seed);
			int32 NextGroupID = 1;

			for (int32 ComponentIndex = 0; ComponentIndex < Components.Num(); ++ComponentIndex)
			{
				const TArray<int32>& Component = Components[ComponentIndex];
				const int32 LocalGroupCount = FMath::Min(GroupsPerComponent[ComponentIndex], Component.Num());
				TArray<int32> Seeds;
				PickSpreadSeeds(Component, LocalGroupCount, Nodes, Random, Seeds);
				const int32 FirstGroupID = NextGroupID;
				TArray<int64> GroupLoad;
				GroupLoad.Init(0, LocalGroupCount);
				int64 ComponentArea = 0;
				for (const int32 Index : Component) ComponentArea += GetBalanceWeight(Nodes[Index], bBalanceByArea);
				const double TargetArea = static_cast<double>(ComponentArea) / FMath::Max(1, LocalGroupCount);
				std::priority_queue<FFrontierNode, std::vector<FFrontierNode>, FFrontierCompare> Frontier;
				uint32 TieBreak = 0;
				for (int32 GroupIndex = 0; GroupIndex < Seeds.Num(); ++GroupIndex)
				{
					const int32 SeedNode = Seeds[GroupIndex];
					const int32 GroupID = FirstGroupID + GroupIndex;
					OutAssignment[SeedNode] = GroupID;
					GroupLoad[GroupIndex] += GetBalanceWeight(Nodes[SeedNode], bBalanceByArea);
					for (const int32 Neighbor : Nodes[SeedNode].Neighbors)
						if (OutAssignment.IsValidIndex(Neighbor) && OutAssignment[Neighbor] == 0)
							Frontier.push({1.0 + static_cast<double>(GroupLoad[GroupIndex]) / FMath::Max(1.0, TargetArea) * 4.0 + Random.FRand() * 0.25, 1.0, Neighbor, GroupIndex, TieBreak++});
				}

				int32 AssignedCount = Seeds.Num();
				while (!Frontier.empty() && AssignedCount < Component.Num())
				{
					const FFrontierNode Current = Frontier.top();
					Frontier.pop();
					if (OutAssignment[Current.Node] != 0) continue;
					const int64 Area = GetBalanceWeight(Nodes[Current.Node], bBalanceByArea);
					const int64 NewLoad = GroupLoad[Current.Group] + Area;
					const double FreshPriority = Current.Distance + static_cast<double>(GroupLoad[Current.Group]) / FMath::Max(1.0, TargetArea) * 4.0;
					if (FreshPriority > Current.Priority + 0.05)
					{
						Frontier.push({FreshPriority, Current.Distance, Current.Node, Current.Group, TieBreak++});
						continue;
					}
					OutAssignment[Current.Node] = FirstGroupID + Current.Group;
					GroupLoad[Current.Group] = NewLoad;
					++AssignedCount;
					for (const int32 Neighbor : Nodes[Current.Node].Neighbors)
					{
						if (!OutAssignment.IsValidIndex(Neighbor) || OutAssignment[Neighbor] != 0) continue;
						const double Distance = Current.Distance + 1.0 + Random.FRand() * 0.2;
						const double Priority = Distance + static_cast<double>(GroupLoad[Current.Group]) / FMath::Max(1.0, TargetArea) * 4.0 + Random.FRand() * 0.1;
						Frontier.push({Priority, Distance, Neighbor, Current.Group, TieBreak++});
					}
				}
				if (AssignedCount < Component.Num())
				{
					// Defensive fallback for malformed/asymmetric neighbor data.
					for (const int32 Index : Component)
						if (OutAssignment[Index] == 0) OutAssignment[Index] = FirstGroupID;
				}
				NextGroupID += LocalGroupCount;
			}
			return true;
		}

		static void GenerateInitialStates(const TArray<FNode>& Nodes, const int32 RequestedStateCount, const float LandShare, const int32 Seed, TArray<int32>& OutOwners)
		{
			constexpr int32 MinLocationsPerState = 15;
			constexpr int32 MaxLocationsPerState = 250;
			constexpr int32 TargetAverageLocationsPerState = 170;
			OutOwners.Init(0, Nodes.Num());
			if (RequestedStateCount <= 0 || Nodes.IsEmpty()) return;
			static_cast<void>(LandShare); // Initial states now cover the selected continents completely.

			// Treat the two largest connected land components as the starting continents.
			TArray<TArray<int32>> Components;
			FindComponents(Nodes, Components);
			Components.Sort([](const TArray<int32>& A, const TArray<int32>& B) { return A.Num() > B.Num(); });
			const int32 SelectedComponentCount = FMath::Min(2, Components.Num());
			TArray<int32> OriginalNodeBySelectedIndex;
			TArray<int32> SelectedIndexByOriginalNode;
			SelectedIndexByOriginalNode.Init(INDEX_NONE, Nodes.Num());
			for (int32 ComponentIndex = 0; ComponentIndex < SelectedComponentCount; ++ComponentIndex)
				for (const int32 OriginalIndex : Components[ComponentIndex])
				{
					SelectedIndexByOriginalNode[OriginalIndex] = OriginalNodeBySelectedIndex.Num();
					OriginalNodeBySelectedIndex.Add(OriginalIndex);
				}

			TArray<FNode> SelectedNodes;
			SelectedNodes.SetNum(OriginalNodeBySelectedIndex.Num());
			for (int32 SelectedIndex = 0; SelectedIndex < OriginalNodeBySelectedIndex.Num(); ++SelectedIndex)
			{
				SelectedNodes[SelectedIndex] = Nodes[OriginalNodeBySelectedIndex[SelectedIndex]];
				SelectedNodes[SelectedIndex].Neighbors.Reset();
			}
			for (int32 SelectedIndex = 0; SelectedIndex < OriginalNodeBySelectedIndex.Num(); ++SelectedIndex)
			{
				const FNode& OriginalNode = Nodes[OriginalNodeBySelectedIndex[SelectedIndex]];
				for (const int32 OriginalNeighbor : OriginalNode.Neighbors)
					if (SelectedIndexByOriginalNode.IsValidIndex(OriginalNeighbor) && SelectedIndexByOriginalNode[OriginalNeighbor] != INDEX_NONE)
						SelectedNodes[SelectedIndex].Neighbors.Add(SelectedIndexByOriginalNode[OriginalNeighbor]);
			}

			const int32 MinPossibleStates = FMath::DivideAndRoundUp(SelectedNodes.Num(), MaxLocationsPerState);
			const int32 MaxPossibleStates = SelectedNodes.Num() / MinLocationsPerState;
			int32 StateCount = FMath::Clamp(
				FMath::Max(FMath::Clamp(RequestedStateCount, 50, 200), FMath::CeilToInt(static_cast<float>(SelectedNodes.Num()) / TargetAverageLocationsPerState)),
				MinPossibleStates,
				MaxPossibleStates);

			TArray<int32> StateBySelectedNode;
			FString PartitionError;
			bool bFoundValidSizes = false;
			for (int32 Attempt = 0; Attempt < 12; ++Attempt)
			{
				if (!BuildConnectedPartition(SelectedNodes, StateCount, Seed + Attempt * 7919, true, StateBySelectedNode, PartitionError))
				{
					UE_LOG(LogTemp, Error, TEXT("Could not partition the selected continents into states: %s"), *PartitionError);
					return;
				}

				TArray<int32> StateLocationCounts;
				int32 GeneratedStateCount = 0;
				for (const int32 StateID : StateBySelectedNode) GeneratedStateCount = FMath::Max(GeneratedStateCount, StateID);
				StateLocationCounts.Init(0, GeneratedStateCount + 1);
				for (const int32 StateID : StateBySelectedNode)
					if (StateLocationCounts.IsValidIndex(StateID)) ++StateLocationCounts[StateID];

				int32 MinCount = MAX_int32;
				int32 MaxCount = 0;
				for (int32 StateID = 1; StateID < StateLocationCounts.Num(); ++StateID)
				{
					MinCount = FMath::Min(MinCount, StateLocationCounts[StateID]);
					MaxCount = FMath::Max(MaxCount, StateLocationCounts[StateID]);
				}
				if (MinCount >= MinLocationsPerState && MaxCount <= MaxLocationsPerState)
				{
					bFoundValidSizes = true;
					break;
				}
				if (MaxCount > MaxLocationsPerState)
					StateCount = FMath::Min(MaxPossibleStates, FMath::Max(StateCount + 1, FMath::DivideAndRoundUp(SelectedNodes.Num(), TargetAverageLocationsPerState - 15)));
				else if (MinCount < MinLocationsPerState)
					StateCount = FMath::Max(MinPossibleStates, StateCount - 1);
			}

			if (!bFoundValidSizes)
				UE_LOG(LogTemp, Warning, TEXT("State partition reached %d states; verify final state-size range in States.csv."), StateCount);

			for (int32 SelectedIndex = 0; SelectedIndex < StateBySelectedNode.Num(); ++SelectedIndex)
			{
				const int32 OriginalIndex = OriginalNodeBySelectedIndex[SelectedIndex];
				OutOwners[OriginalIndex] = StateBySelectedNode[SelectedIndex];
			}
		}

		static FString JoinSorted(const TSet<int32>& Values)
		{
			TArray<int32> Sorted = Values.Array();
			Sorted.Sort();
			FString Result;
			for (int32 Index = 0; Index < Sorted.Num(); ++Index)
			{
				if (Index) Result += TEXT(";");
				Result += FString::FromInt(Sorted[Index]);
			}
			return Result;
		}

		static FString JoinSorted(const TArray<int32>& Values)
		{
			TArray<int32> Sorted = Values;
			Sorted.Sort();
			FString Result;
			for (int32 Index = 0; Index < Sorted.Num(); ++Index)
			{
				if (Index) Result += TEXT(";");
				Result += FString::FromInt(Sorted[Index]);
			}
			return Result;
		}

		static bool SaveCsv(const FString& Path, const FString& Data, FString& OutError)
		{
			IFileManager::Get().MakeDirectory(*FPaths::GetPath(Path), true);
			if (FFileHelper::SaveStringToFile(Data, *Path, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM)) return true;
			OutError = FString::Printf(TEXT("Could not save hierarchy CSV: %s"), *Path);
			return false;
		}

		static void BuildSubgraph(const TArray<int32>& GlobalNodeIndices, const TArray<FNode>& AllNodes, TArray<FNode>& OutNodes)
		{
			OutNodes.SetNum(GlobalNodeIndices.Num());
			TMap<int32, int32> LocalIndexByGlobalIndex;
			LocalIndexByGlobalIndex.Reserve(GlobalNodeIndices.Num());
			for (int32 LocalIndex = 0; LocalIndex < GlobalNodeIndices.Num(); ++LocalIndex)
			{
				const int32 GlobalIndex = GlobalNodeIndices[LocalIndex];
				if (!AllNodes.IsValidIndex(GlobalIndex)) continue;
				OutNodes[LocalIndex] = AllNodes[GlobalIndex];
				OutNodes[LocalIndex].Neighbors.Reset();
				LocalIndexByGlobalIndex.Add(GlobalIndex, LocalIndex);
			}

			for (int32 LocalIndex = 0; LocalIndex < GlobalNodeIndices.Num(); ++LocalIndex)
			{
				const int32 GlobalIndex = GlobalNodeIndices[LocalIndex];
				if (!AllNodes.IsValidIndex(GlobalIndex)) continue;
				for (const int32 GlobalNeighbor : AllNodes[GlobalIndex].Neighbors)
					if (const int32* LocalNeighbor = LocalIndexByGlobalIndex.Find(GlobalNeighbor))
						OutNodes[LocalIndex].Neighbors.Add(*LocalNeighbor);
			}
		}

		static bool TryPartitionDuchy(const TArray<int32>& DuchyNodeIndices, const TArray<FNode>& Locations,
			const int32 VassalCount, const int32 Seed, int32& OutDemesneGroup, TArray<int32>& OutGroupByLocalNode)
		{
			TArray<FNode> DuchyNodes;
			BuildSubgraph(DuchyNodeIndices, Locations, DuchyNodes);
			const int32 DesiredGroupCount = VassalCount + 1;
			for (int32 Attempt = 0; Attempt < 16; ++Attempt)
			{
				FString PartitionError;
				TArray<int32> CandidateAssignment;
				if (!BuildConnectedPartition(DuchyNodes, DesiredGroupCount, Seed + Attempt * 104729, false, CandidateAssignment, PartitionError)) continue;

				TArray<int32> GroupSizes;
				for (const int32 GroupID : CandidateAssignment)
				{
					if (GroupSizes.Num() < GroupID + 1) GroupSizes.SetNumZeroed(GroupID + 1);
					++GroupSizes[GroupID];
				}
				if (GroupSizes.Num() != DesiredGroupCount + 1) continue;

				for (int32 DemesneCandidate = 1; DemesneCandidate < GroupSizes.Num(); ++DemesneCandidate)
				{
					const int32 DemesneSize = GroupSizes[DemesneCandidate];
					if (DemesneSize < WorldMapPoliticalRules::DuchyMinimumPersonalLocations ||
						DemesneSize > WorldMapPoliticalRules::DuchyMaximumPersonalLocations) continue;

					bool bValidCounties = true;
					for (int32 GroupID = 1; GroupID < GroupSizes.Num(); ++GroupID)
					{
						if (GroupID == DemesneCandidate) continue;
						if (GroupSizes[GroupID] < WorldMapPoliticalRules::CountyMinimumLocations ||
							GroupSizes[GroupID] > WorldMapPoliticalRules::CountyMaximumLocationsForInitialDistribution)
						{
							bValidCounties = false;
							break;
						}
					}
					if (bValidCounties)
					{
						OutDemesneGroup = DemesneCandidate;
						OutGroupByLocalNode = MoveTemp(CandidateAssignment);
						return true;
					}
				}
			}
			return false;
		}

		static void GenerateInitialFeudalTitles(const TArray<FNode>& Locations, const TArray<int32>& StateByLocation,
			const int32 StateCount, const int32 Seed, TArray<FWorldMapFeudalTitleEntity>& OutTitles,
			TArray<int32>& OutTitleByLocation, TArray<int32>& OutDuchyByLocation, TArray<int32>& OutCountyByLocation)
		{
			constexpr int32 MinimumDuchyLocations = WorldMapPoliticalRules::DuchyMinimumPersonalLocations +
				WorldMapPoliticalRules::DuchyMinimumVassals * WorldMapPoliticalRules::CountyMinimumLocations;
			constexpr int32 PreferredMaximumDuchyLocations = 112;
			OutTitles.Reset();
			OutTitleByLocation.Init(0, Locations.Num() + 1);
			OutDuchyByLocation.Init(0, Locations.Num() + 1);
			OutCountyByLocation.Init(0, Locations.Num() + 1);
			int32 NextTitleID = 1;

			for (int32 StateID = 1; StateID <= StateCount; ++StateID)
			{
				TArray<int32> StateNodeIndices;
				for (int32 NodeIndex = 0; NodeIndex < StateByLocation.Num(); ++NodeIndex)
					if (StateByLocation[NodeIndex] == StateID) StateNodeIndices.Add(NodeIndex);
				if (StateNodeIndices.Num() < MinimumDuchyLocations) continue;

				const int32 MinDuchies = FMath::DivideAndRoundUp(StateNodeIndices.Num(), PreferredMaximumDuchyLocations);
				const int32 MaxDuchies = StateNodeIndices.Num() / MinimumDuchyLocations;
				const int32 TargetDuchies = FMath::Clamp(FMath::RoundToInt(static_cast<float>(StateNodeIndices.Num()) / 85.0f), MinDuchies, MaxDuchies);
				TArray<FNode> StateNodes;
				BuildSubgraph(StateNodeIndices, Locations, StateNodes);
				TArray<int32> DuchyByLocalNode;
				FString PartitionError;
				if (!BuildConnectedPartition(StateNodes, TargetDuchies, Seed ^ (StateID * 0x45D9F3B), false, DuchyByLocalNode, PartitionError)) continue;

				int32 ActualDuchyCount = 0;
				for (const int32 DuchyGroupID : DuchyByLocalNode) ActualDuchyCount = FMath::Max(ActualDuchyCount, DuchyGroupID);
				TArray<TArray<int32>> DuchyMembers;
				DuchyMembers.SetNum(ActualDuchyCount + 1);
				for (int32 LocalIndex = 0; LocalIndex < DuchyByLocalNode.Num(); ++LocalIndex)
				{
					const int32 DuchyGroupID = DuchyByLocalNode[LocalIndex];
					if (DuchyMembers.IsValidIndex(DuchyGroupID)) DuchyMembers[DuchyGroupID].Add(StateNodeIndices[LocalIndex]);
				}

				for (int32 DuchyGroupID = 1; DuchyGroupID < DuchyMembers.Num(); ++DuchyGroupID)
				{
					const TArray<int32>& DuchyNodeIndices = DuchyMembers[DuchyGroupID];
					if (DuchyNodeIndices.Num() < MinimumDuchyLocations || DuchyNodeIndices.Num() > PreferredMaximumDuchyLocations) continue;

					const int32 VassalCount = FMath::Clamp(FMath::RoundToInt(
						static_cast<float>(DuchyNodeIndices.Num() - WorldMapPoliticalRules::DuchyMinimumPersonalLocations) / 18.0f),
						WorldMapPoliticalRules::DuchyMinimumVassals, WorldMapPoliticalRules::DuchyVassalSoftLimit);
					int32 DemesneGroupID = INDEX_NONE;
					TArray<int32> GroupByLocalNode;
					if (!TryPartitionDuchy(DuchyNodeIndices, Locations, VassalCount,
						Seed ^ (StateID * 0x27D4EB2D) ^ (DuchyGroupID * 0x165667B1), DemesneGroupID, GroupByLocalNode)) continue;

					TArray<TArray<int32>> TitleGroups;
					TitleGroups.SetNum(VassalCount + 2);
					for (int32 LocalIndex = 0; LocalIndex < GroupByLocalNode.Num(); ++LocalIndex)
					{
						const int32 GroupID = GroupByLocalNode[LocalIndex];
						if (TitleGroups.IsValidIndex(GroupID)) TitleGroups[GroupID].Add(DuchyNodeIndices[LocalIndex]);
					}

					FWorldMapFeudalTitleEntity Duchy;
					Duchy.TitleID = NextTitleID++;
					Duchy.SovereignStateID = StateID;
					Duchy.Rank = EWorldMapFeudalRank::Duchy;
					Duchy.Name = FString::Printf(TEXT("Duchy %d"), Duchy.TitleID);
					Duchy.DirectLocationLimitBeforePenalties = WorldMapPoliticalRules::DuchyMaximumPersonalLocations;
					Duchy.MinimumDirectLocations = WorldMapPoliticalRules::DuchyMinimumPersonalLocations;
					Duchy.MinimumVassals = WorldMapPoliticalRules::DuchyMinimumVassals;
					Duchy.VassalLimitBeforePenalties = WorldMapPoliticalRules::DuchyVassalSoftLimit;
					Duchy.DirectLocationIDs.Reserve(TitleGroups[DemesneGroupID].Num());
					for (const int32 NodeIndex : TitleGroups[DemesneGroupID])
					{
						const int32 LocationID = Locations[NodeIndex].ID;
						Duchy.DirectLocationIDs.Add(LocationID);
						if (OutTitleByLocation.IsValidIndex(LocationID)) OutTitleByLocation[LocationID] = Duchy.TitleID;
					}
					for (const int32 NodeIndex : DuchyNodeIndices)
					{
						const int32 LocationID = Locations[NodeIndex].ID;
						if (OutDuchyByLocation.IsValidIndex(LocationID)) OutDuchyByLocation[LocationID] = Duchy.TitleID;
					}
					const int32 DuchyTitleIndex = OutTitles.Add(Duchy);

					for (int32 CountyGroupID = 1; CountyGroupID < TitleGroups.Num(); ++CountyGroupID)
					{
						if (CountyGroupID == DemesneGroupID) continue;
						FWorldMapFeudalTitleEntity County;
						County.TitleID = NextTitleID++;
						County.SovereignStateID = StateID;
						County.LiegeTitleID = Duchy.TitleID;
						County.Rank = EWorldMapFeudalRank::County;
						County.Name = FString::Printf(TEXT("County %d"), County.TitleID);
						for (const int32 NodeIndex : TitleGroups[CountyGroupID])
						{
							const int32 LocationID = Locations[NodeIndex].ID;
							County.DirectLocationIDs.Add(LocationID);
							if (OutTitleByLocation.IsValidIndex(LocationID)) OutTitleByLocation[LocationID] = County.TitleID;
							if (OutCountyByLocation.IsValidIndex(LocationID)) OutCountyByLocation[LocationID] = County.TitleID;
						}
						OutTitles.Add(County);
						OutTitles[DuchyTitleIndex].VassalTitleIDs.Add(County.TitleID);
					}
				}
			}

			// A failed/over-constrained partition must not leave sovereign land with
			// DuchyID 0: that made the duchy fill disappear and produced no label path.
			// Keep any residual demesne under one fallback duchy for that state. It may
			// exceed the soft administration limit, but remains selectable and labeled.
			for (int32 StateID = 1; StateID <= StateCount; ++StateID)
			{
				TArray<int32> ResidualLocationIDs;
				for (int32 NodeIndex = 0; NodeIndex < StateByLocation.Num(); ++NodeIndex)
				{
					if (StateByLocation[NodeIndex] != StateID || !Locations.IsValidIndex(NodeIndex)) continue;
					const int32 LocationID = Locations[NodeIndex].ID;
					if (OutDuchyByLocation.IsValidIndex(LocationID) && OutDuchyByLocation[LocationID] == 0)
						ResidualLocationIDs.Add(LocationID);
				}
				if (ResidualLocationIDs.IsEmpty()) continue;

				FWorldMapFeudalTitleEntity FallbackDuchy;
				FallbackDuchy.TitleID = NextTitleID++;
				FallbackDuchy.SovereignStateID = StateID;
				FallbackDuchy.Rank = EWorldMapFeudalRank::Duchy;
				FallbackDuchy.Name = FString::Printf(TEXT("Duchy %d"), FallbackDuchy.TitleID);
				FallbackDuchy.DirectLocationLimitBeforePenalties = WorldMapPoliticalRules::DuchyMaximumPersonalLocations;
				FallbackDuchy.MinimumDirectLocations = WorldMapPoliticalRules::DuchyMinimumPersonalLocations;
				FallbackDuchy.MinimumVassals = WorldMapPoliticalRules::DuchyMinimumVassals;
				FallbackDuchy.VassalLimitBeforePenalties = WorldMapPoliticalRules::DuchyVassalSoftLimit;
				FallbackDuchy.DirectLocationIDs = MoveTemp(ResidualLocationIDs);
				for (const int32 LocationID : FallbackDuchy.DirectLocationIDs)
				{
					if (OutTitleByLocation.IsValidIndex(LocationID)) OutTitleByLocation[LocationID] = FallbackDuchy.TitleID;
					if (OutDuchyByLocation.IsValidIndex(LocationID)) OutDuchyByLocation[LocationID] = FallbackDuchy.TitleID;
				}
				OutTitles.Add(MoveTemp(FallbackDuchy));
			}
	}
	}

	bool Generate(const FString& LocationsCsvPath, const FString& LocationProfilesCsvPath, const FString& LocationHierarchyCsvPath, const FString& ProvincesCsvPath, const FString& RegionsCsvPath, const FString& StatesCsvPath, const FString& FeudalTitlesCsvPath, const int32 RequestedProvinceCount, const int32 RequestedRegionCount, const int32 InitialStateCount, const float InitialStateLandShare, const float InitialTownShare, const float InitialCityShare, const int32 Seed, FGeneratedHierarchy& OutHierarchy, FString& OutError)
	{
		TArray<FNode> Locations;
		if (!ReadLocations(LocationsCsvPath, Locations, OutError)) return false;
		TArray<double> PopulationByID;
		PopulationByID.Init(0.0, Locations.Num() + 1);
		const bool bHasPopulationData = ReadPopulationEstimates(LocationProfilesCsvPath, PopulationByID);
		for (FNode& Location : Locations)
			Location.Population = bHasPopulationData && PopulationByID.IsValidIndex(Location.ID)
				? PopulationByID[Location.ID] : static_cast<double>(Location.Area);

		TArray<int32> ProvinceAssignment;
		if (!BuildConnectedPartition(Locations, FMath::Clamp(RequestedProvinceCount, 1, Locations.Num()), Seed, false, ProvinceAssignment, OutError)) return false;
		int32 ProvinceCount = 0;
		for (const int32 ID : ProvinceAssignment) ProvinceCount = FMath::Max(ProvinceCount, ID);

		TArray<FNode> Provinces;
		Provinces.SetNum(ProvinceCount);
		TArray<TSet<int32>> ProvinceNeighbors;
		ProvinceNeighbors.SetNum(ProvinceCount);
		for (int32 Index = 0; Index < Locations.Num(); ++Index)
		{
			const int32 ProvinceID = ProvinceAssignment[Index];
			FNode& Province = Provinces[ProvinceID - 1];
			Province.ID = ProvinceID;
			Province.Area += Locations[Index].Area;
			Province.U += Locations[Index].U * Locations[Index].Area;
			Province.V += Locations[Index].V * Locations[Index].Area;
			for (const int32 Neighbor : Locations[Index].Neighbors)
			{
				if (!Locations.IsValidIndex(Neighbor)) continue;
				const int32 NeighborProvince = ProvinceAssignment[Neighbor];
				if (NeighborProvince != ProvinceID) ProvinceNeighbors[ProvinceID - 1].Add(NeighborProvince);
			}
		}
		for (int32 ProvinceIndex = 0; ProvinceIndex < Provinces.Num(); ++ProvinceIndex)
		{
			FNode& Province = Provinces[ProvinceIndex];
			Province.U /= FMath::Max<int64>(1, Province.Area);
			Province.V /= FMath::Max<int64>(1, Province.Area);
			for (const int32 NeighborID : ProvinceNeighbors[ProvinceIndex]) Province.Neighbors.Add(NeighborID - 1);
		}

		TArray<int32> RegionByProvince;
		if (!BuildConnectedPartition(Provinces, FMath::Clamp(RequestedRegionCount, 1, Provinces.Num()), Seed ^ 0x531A2, true, RegionByProvince, OutError)) return false;
		int32 RegionCount = 0;
		for (const int32 ID : RegionByProvince) RegionCount = FMath::Max(RegionCount, ID);

		TArray<int32> StateByNode;
		GenerateInitialStates(Locations, FMath::Clamp(InitialStateCount, 50, 200), InitialStateLandShare, Seed ^ 0x35A71, StateByNode);
		int32 StateCount = 0;
		for (const int32 ID : StateByNode) StateCount = FMath::Max(StateCount, ID);
		GenerateInitialFeudalTitles(Locations, StateByNode, StateCount, Seed ^ 0x51ED270B,
			OutHierarchy.FeudalTitles, OutHierarchy.FeudalTitleByLocation, OutHierarchy.DuchyByLocation, OutHierarchy.CountyByLocation);

		OutHierarchy.ProvinceByLocation.Init(0, Locations.Num() + 1);
		OutHierarchy.RegionByLocation.Init(0, Locations.Num() + 1);
		OutHierarchy.StateByLocation.Init(0, Locations.Num() + 1);
		OutHierarchy.RankByLocation.Init(static_cast<uint8>(EWorldMapLocationRank::Settlement), Locations.Num() + 1);
		OutHierarchy.ProvinceCenterByLocation.Init(0, Locations.Num() + 1);
		OutHierarchy.StateCapitalByLocation.Init(0, Locations.Num() + 1);
		OutHierarchy.ProvinceCount = ProvinceCount;
		OutHierarchy.RegionCount = RegionCount;
		OutHierarchy.StateCount = StateCount;
		for (int32 Index = 0; Index < Locations.Num(); ++Index)
		{
			const int32 LocationID = Index + 1;
			OutHierarchy.ProvinceByLocation[LocationID] = ProvinceAssignment[Index];
			OutHierarchy.RegionByLocation[LocationID] = RegionByProvince[ProvinceAssignment[Index] - 1];
			OutHierarchy.StateByLocation[LocationID] = StateByNode[Index];
		}

		FRandomStream SocietyRandom(Seed ^ 0x72A41);
		const float CityChance = FMath::Clamp(InitialCityShare, 0.0f, 1.0f);
		const float TownChance = FMath::Clamp(InitialTownShare, 0.0f, 1.0f - CityChance);
		for (const FNode& Location : Locations)
		{
			if (Location.Population <= 0.0) continue;
			const float Roll = SocietyRandom.FRand();
			if (Roll < CityChance) OutHierarchy.RankByLocation[Location.ID] = static_cast<uint8>(EWorldMapLocationRank::City);
			else if (Roll < CityChance + TownChance) OutHierarchy.RankByLocation[Location.ID] = static_cast<uint8>(EWorldMapLocationRank::Town);
		}

		TArray<FGroupStats> ProvinceStats, RegionStats, StateStats;
		ProvinceStats.SetNum(ProvinceCount + 1);
		RegionStats.SetNum(RegionCount + 1);
		StateStats.SetNum(StateCount + 1);
		for (int32 Index = 0; Index < Locations.Num(); ++Index)
		{
			const int32 LocationID = Index + 1;
			const int32 ProvinceID = ProvinceAssignment[Index];
			const int32 RegionID = RegionByProvince[ProvinceID - 1];
			const int32 StateID = StateByNode[Index];
			const FNode& Location = Locations[Index];
			FGroupStats& P = ProvinceStats[ProvinceID];
			P.Area += Location.Area; ++P.Count; P.SumU += Location.U * Location.Area; P.SumV += Location.V * Location.Area; P.Members.Add(LocationID);
			FGroupStats& R = RegionStats[RegionID];
			R.Area += Location.Area; ++R.Count; R.SumU += Location.U * Location.Area; R.SumV += Location.V * Location.Area;
			if (StateID > 0)
			{
				FGroupStats& S = StateStats[StateID];
				S.Area += Location.Area;
				++S.Count;
				S.Members.Add(LocationID);
			}
			for (const int32 NeighborIndex : Location.Neighbors)
			{
				if (!Locations.IsValidIndex(NeighborIndex)) continue;
				const int32 NeighborProvince = ProvinceAssignment[NeighborIndex];
				const int32 NeighborRegion = RegionByProvince[NeighborProvince - 1];
				if (NeighborProvince != ProvinceID) P.Neighbors.Add(NeighborProvince);
				if (NeighborRegion != RegionID) R.Neighbors.Add(NeighborRegion);
			}
		}
		for (int32 ProvinceID = 1; ProvinceID <= ProvinceCount; ++ProvinceID)
			RegionStats[RegionByProvince[ProvinceID - 1]].Members.Add(ProvinceID);
		for (int32 ProvinceID = 1; ProvinceID <= ProvinceCount; ++ProvinceID)
		{
			const int32 CenterID = SelectPopulationWeightedLocation(ProvinceStats[ProvinceID].Members, Locations, SocietyRandom);
			if (OutHierarchy.ProvinceCenterByLocation.IsValidIndex(CenterID)) OutHierarchy.ProvinceCenterByLocation[CenterID] = 1;
		}
		for (int32 StateID = 1; StateID <= StateCount; ++StateID)
		{
			const int32 CapitalID = SelectPopulationWeightedLocation(StateStats[StateID].Members, Locations, SocietyRandom);
			if (OutHierarchy.StateCapitalByLocation.IsValidIndex(CapitalID)) OutHierarchy.StateCapitalByLocation[CapitalID] = 1;
		}

		FString HierarchyCsv = TEXT("LocationID,ProvinceID,RegionID,StateID,FeudalTitleID,DuchyTitleID,CountyTitleID,LocationRank,IsProvinceCenter,IsStateCapital\n");
		HierarchyCsv.Reserve(Locations.Num() * 20);
		for (int32 Index = 0; Index < Locations.Num(); ++Index)
		{
			const int32 LocationID = Index + 1;
			HierarchyCsv += FString::Printf(TEXT("%d,%d,%d,%d,%d,%d,%d,%d,%d,%d\n"), LocationID, ProvinceAssignment[Index], RegionByProvince[ProvinceAssignment[Index] - 1], StateByNode[Index],
				OutHierarchy.FeudalTitleByLocation[LocationID], OutHierarchy.DuchyByLocation[LocationID], OutHierarchy.CountyByLocation[LocationID], OutHierarchy.RankByLocation[LocationID], OutHierarchy.ProvinceCenterByLocation[LocationID], OutHierarchy.StateCapitalByLocation[LocationID]);
		}

		FString ProvincesCsv = TEXT("ProvinceID,RegionID,LocationCount,LandPixels,CenterU,CenterV,Neighbors\n");
		for (int32 ID = 1; ID <= ProvinceCount; ++ID)
		{
			const FGroupStats& S = ProvinceStats[ID];
			const int32 RegionID = RegionByProvince[ID - 1];
			ProvincesCsv += FString::Printf(TEXT("%d,%d,%d,%lld,%.8f,%.8f,%s\n"), ID, RegionID, S.Count, S.Area, S.SumU / FMath::Max<int64>(1, S.Area), S.SumV / FMath::Max<int64>(1, S.Area), *JoinSorted(S.Neighbors));
		}

		FString RegionsCsv = TEXT("RegionID,ProvinceCount,LocationCount,LandPixels,CenterU,CenterV,ProvinceIDs,Neighbors\n");
		for (int32 ID = 1; ID <= RegionCount; ++ID)
		{
			const FGroupStats& S = RegionStats[ID];
			TSet<int32> RegionNeighbors;
			for (const int32 ProvinceID : S.Members)
				for (const int32 NeighborProvince : ProvinceNeighbors[ProvinceID - 1])
				{
					const int32 NeighborRegion = RegionByProvince[NeighborProvince - 1];
					if (NeighborRegion != ID) RegionNeighbors.Add(NeighborRegion);
				}
			RegionsCsv += FString::Printf(TEXT("%d,%d,%d,%lld,%.8f,%.8f,%s,%s\n"), ID, S.Members.Num(), S.Count, S.Area, S.SumU / FMath::Max<int64>(1, S.Area), S.SumV / FMath::Max<int64>(1, S.Area), *JoinSorted(S.Members), *JoinSorted(RegionNeighbors));
		}

		FString StatesCsv = TEXT("StateID,Name,LocationCount,LandPixels,LocationIDs,LeaderID,Treasury,MonthlyIncome,SovereignStateID,IsIndependent,VassalStateIDs\n");
		for (int32 ID = 1; ID <= StateCount; ++ID)
		{
			const FGroupStats& S = StateStats[ID];
			FString Members;
			TArray<int32> SortedMembers = S.Members;
			SortedMembers.Sort();
			for (int32 Index = 0; Index < SortedMembers.Num(); ++Index) { if (Index) Members += TEXT(";"); Members += FString::FromInt(SortedMembers[Index]); }
			StatesCsv += FString::Printf(TEXT("%d,State %d,%d,%lld,%s,%d,0.0,0.0,0,1,\n"), ID, ID, S.Count, S.Area, *Members, ID);
		}

		FString FeudalTitlesCsv = TEXT("TitleID,SovereignStateID,LiegeTitleID,Rank,Name,DirectLocationCount,MinimumDirectLocations,DirectLocationLimit,MinimumVassals,VassalLimit,LeaderID,DirectLocationIDs\n");
		for (const FWorldMapFeudalTitleEntity& Title : OutHierarchy.FeudalTitles)
		{
			FString DirectLocations;
			for (int32 Index = 0; Index < Title.DirectLocationIDs.Num(); ++Index)
			{
				if (Index > 0) DirectLocations += TEXT(";");
				DirectLocations += FString::FromInt(Title.DirectLocationIDs[Index]);
			}
			const TCHAR* RankName = Title.Rank == EWorldMapFeudalRank::Duchy ? TEXT("Duchy") : TEXT("County");
			const int32 LeaderID = StateCount + Title.TitleID;
			FeudalTitlesCsv += FString::Printf(TEXT("%d,%d,%d,%s,%s,%d,%d,%d,%d,%d,%d,%s\n"), Title.TitleID, Title.SovereignStateID, Title.LiegeTitleID,
				RankName, *Title.Name, Title.DirectLocationIDs.Num(), Title.MinimumDirectLocations, Title.DirectLocationLimitBeforePenalties,
				Title.MinimumVassals, Title.VassalLimitBeforePenalties, LeaderID, *DirectLocations);
		}

		if (!SaveCsv(LocationHierarchyCsvPath, HierarchyCsv, OutError) || !SaveCsv(ProvincesCsvPath, ProvincesCsv, OutError) ||
			!SaveCsv(RegionsCsvPath, RegionsCsv, OutError) || !SaveCsv(StatesCsvPath, StatesCsv, OutError) ||
			!SaveCsv(FeudalTitlesCsvPath, FeudalTitlesCsv, OutError)) return false;
		return true;
	}
}
