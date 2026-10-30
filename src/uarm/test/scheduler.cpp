#include "../uarm/scheduler.h"

#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <vector>

namespace {
    uint64_t operator""_mhz(uint64_t valueMhz) { return valueMhz * 1000000; }

    class DispatchDelegate {
       public:
        struct Invocation {
            uint32_t taskType;
            uint32_t batchedTicks;
        };

       public:
        void Reset() { invocations.clear(); }

        size_t GetInvocationCount() const { return invocations.size(); }

        const Invocation& GetInvocation(size_t index) const { return invocations[index]; }

        void ExpectInvocation(size_t index, uint32_t taskType, uint32_t batchedTicks) const {
            ASSERT_LT(index, GetInvocationCount());
            EXPECT_EQ(invocations[index].taskType, taskType);
            EXPECT_EQ(invocations[index].batchedTicks, batchedTicks);
        }

        uint32_t DispatchTicks(uint32_t taskType, uint32_t batchedTicks) {
            invocations.push_back({taskType, batchedTicks});

            return BatchedTicksForInvocation(invocations.size() - 1);
        }

        virtual uint32_t BatchedTicksForInvocation(uint32_t invocationIndex) {
            return invocations[invocationIndex].batchedTicks;
        }

       protected:
        std::vector<Invocation> invocations;
    };

    TEST(Scheduler, CanStopAfterAResetRequestWithoutDispatchingOtherTasks) {
        struct Delegate {
            Scheduler<Delegate>* scheduler = nullptr;
            std::vector<uint32_t> tasks;
            uint32_t DispatchTicks(uint32_t type, uint32_t ticks) {
                tasks.push_back(type);
                if (type == SCHEDULER_TASK_TIMER) {
                    scheduler->StopAfterCurrentTask();
                    return 0;
                }
                return ticks;
            }
        } delegate;
        Scheduler<Delegate> scheduler(delegate);
        delegate.scheduler = &scheduler;
        scheduler.ScheduleTask(SCHEDULER_TASK_TIMER, 10_usec, 1);
        scheduler.ScheduleTask(SCHEDULER_TASK_RTC, 20_usec, 1);
        scheduler.Advance(20, 1_mhz);
        ASSERT_EQ(delegate.tasks.size(), 1u);
        EXPECT_EQ(delegate.tasks[0], static_cast<uint32_t>(SCHEDULER_TASK_TIMER));
        scheduler.Advance(0, 1_mhz);
        ASSERT_EQ(delegate.tasks.size(), 2u);
        EXPECT_EQ(delegate.tasks[1], static_cast<uint32_t>(SCHEDULER_TASK_RTC));
    }

    TEST(Scheduler, FrequencySchedulingPreservesFractionalNanoseconds) {
        struct Counter {
            uint64_t ticks = 0;
            uint32_t DispatchTicks(uint32_t, uint32_t batch) {
                ticks += batch;
                return batch;
            }
        } pxa270, pxa255;
        Scheduler<Counter> timer270(pxa270), timer255(pxa255);
        timer270.ScheduleTaskFrequency(SCHEDULER_TASK_TIMER, 3250000, 100);
        timer255.ScheduleTaskFrequency(SCHEDULER_TASK_TIMER, 3686400, 128);
        timer270.Advance(999999999, 1000000000);
        timer255.Advance(999999999, 1000000000);
        EXPECT_EQ(pxa270.ticks, 3249900u);
        EXPECT_EQ(pxa255.ticks, 3686272u);
        timer270.Advance(1, 1000000000);
        timer255.Advance(1, 1000000000);
        EXPECT_EQ(pxa270.ticks, 3250000u);
        EXPECT_EQ(pxa255.ticks, 3686400u);
    }

    TEST(Scheduler, TakingPendingTicksPreservesPhaseWithoutDoubleDispatch) {
        struct Counter {
            Scheduler<Counter>* scheduler = nullptr;
            uint64_t ticks = 0;
            uint32_t DispatchTicks(uint32_t type, uint32_t batch) {
                EXPECT_TRUE(scheduler->IsDispatchingTask(type));
                EXPECT_EQ(scheduler->TakePendingTicks(type, 1), 0u); // Batch is already in flight.
                ticks += batch;
                return batch;
            }
        } counter;
        Scheduler<Counter> scheduler(counter);
        counter.scheduler = &scheduler;
        scheduler.ScheduleTaskFrequency(SCHEDULER_TASK_TIMER, 3250000, 100);
        scheduler.Advance(1000, 1000000000);
        EXPECT_EQ(counter.ticks, 0u);
        EXPECT_EQ(scheduler.TakePendingTicks(SCHEDULER_TASK_TIMER, 1), 3u);
        EXPECT_FALSE(scheduler.IsDispatchingTask(SCHEDULER_TASK_TIMER));
        scheduler.Advance(230, 1000000000);
        EXPECT_EQ(counter.ticks, 0u);
        scheduler.Advance(1, 1000000000);
        EXPECT_EQ(counter.ticks, 1u); // Fourth tick at ceil(4e9 / 3.25e6) nanoseconds.
        scheduler.UnscheduleTask(SCHEDULER_TASK_TIMER);
        scheduler.Advance(10000, 1000000000);
        EXPECT_EQ(scheduler.TakePendingTicks(SCHEDULER_TASK_TIMER, 1), 0u);
        scheduler.Advance(10000, 1000000000);
        EXPECT_EQ(counter.ticks, 1u); // A gated clock must stay gated.
    }

    TEST(Scheduler, FrequencyPhaseSurvivesSnapshot) {
        struct Counter {
            unsigned ticks = 0;
            uint32_t DispatchTicks(uint32_t, uint32_t batch) { ticks += batch; return batch; }
        } original, restored;
        Scheduler<Counter> first(original), second(restored);
        first.ScheduleTaskFrequency(SCHEDULER_TASK_TIMER, 3250000, 1);
        first.Advance(1000, 1000000000);
        EXPECT_EQ(original.ticks, 3u);
        Savestate<ChunkType> state;
        ASSERT_TRUE(state.Save(first));
        SavestateLoader<ChunkType> loader;
        ASSERT_TRUE(loader.Load(state.GetBuffer(), state.GetSize(), second));
        first.Advance(1000, 1000000000);
        second.Advance(1000, 1000000000);
        EXPECT_EQ(original.ticks - 3, restored.ticks);
        EXPECT_EQ(restored.ticks, 3u);
        first.Advance(1, 1000000000);
        second.Advance(1, 1000000000);
        EXPECT_EQ(original.ticks - 3, restored.ticks);
    }

    TEST(Scheduler, CpuCycleConversionKeepsFractionAcrossCallsAndSnapshots) {
        struct Counter {
            unsigned ticks = 0;
            uint32_t DispatchTicks(uint32_t, uint32_t batch) { ticks += batch; return batch; }
        } original, restored;
        Scheduler<Counter> first(original), second(restored);
        first.ScheduleTask(SCHEDULER_TASK_TIMER, 1_usec, 1);
        first.Advance(1, 3000000);
        EXPECT_EQ(first.GetTime(), 333u);
        EXPECT_EQ(first.CyclesToNextUpdate(3000000), 2u);

        Savestate<ChunkType> state;
        ASSERT_TRUE(state.Save(first));
        SavestateLoader<ChunkType> loader;
        ASSERT_TRUE(loader.Load(state.GetBuffer(), state.GetSize(), second));
        first.Advance(2, 3000000);
        second.Advance(2, 3000000);
        EXPECT_EQ(first.GetTime(), 1000u);
        EXPECT_EQ(second.GetTime(), first.GetTime());
        EXPECT_EQ(original.ticks, 1u);
        EXPECT_EQ(restored.ticks, 1u);
    }

    TEST(Scheduler, CpuFrequencyChangePreservesSubNanosecondTime) {
        DispatchDelegate delegate;
        Scheduler<DispatchDelegate> scheduler(delegate);
        scheduler.ScheduleTask(SCHEDULER_TASK_TIMER, 1_usec, 1);
        scheduler.Advance(1, 3000000);
        EXPECT_EQ(scheduler.CyclesToNextUpdate(6000000), 4u);
        scheduler.Advance(4, 6000000);
        EXPECT_EQ(scheduler.GetTime(), 1000u);
        EXPECT_EQ(delegate.GetInvocationCount(), 1u);
    }

    TEST(Scheduler, CpuCycleConversionDoesNotOverflowIntermediateProduct) {
        DispatchDelegate delegate;
        Scheduler<DispatchDelegate> scheduler(delegate);
        scheduler.Advance(1000000000000ull, 1000000000);
        EXPECT_EQ(scheduler.GetTime(), 1000000000000ull);
    }

    TEST(Scheduler, TasksAreScheduledInAppropiateOrder) {
        DispatchDelegate dispatchDelegate;
        Scheduler<DispatchDelegate> scheduler(dispatchDelegate);

        scheduler.ScheduleTask(SCHEDULER_TASK_TIMER, 50_usec, 1);
        scheduler.ScheduleTask(SCHEDULER_TASK_RTC, 110_usec, 1);

        scheduler.Advance(49, 1_mhz);
        EXPECT_EQ(dispatchDelegate.GetInvocationCount(), static_cast<size_t>(0));

        scheduler.Advance(1, 1_mhz);
        EXPECT_EQ(dispatchDelegate.GetInvocationCount(), static_cast<size_t>(1));
        dispatchDelegate.ExpectInvocation(0, SCHEDULER_TASK_TIMER, 1);
        dispatchDelegate.Reset();

        scheduler.Advance(49, 1_mhz);
        EXPECT_EQ(dispatchDelegate.GetInvocationCount(), static_cast<size_t>(0));

        scheduler.Advance(1, 1_mhz);
        EXPECT_EQ(dispatchDelegate.GetInvocationCount(), static_cast<size_t>(1));
        dispatchDelegate.ExpectInvocation(0, SCHEDULER_TASK_TIMER, 1);
        dispatchDelegate.Reset();

        scheduler.Advance(9, 1_mhz);
        EXPECT_EQ(dispatchDelegate.GetInvocationCount(), static_cast<size_t>(0));

        scheduler.Advance(1, 1_mhz);
        EXPECT_EQ(dispatchDelegate.GetInvocationCount(), static_cast<size_t>(1));
        dispatchDelegate.ExpectInvocation(0, SCHEDULER_TASK_RTC, 1);
        dispatchDelegate.Reset();

        scheduler.Advance(39, 1_mhz);
        EXPECT_EQ(dispatchDelegate.GetInvocationCount(), static_cast<size_t>(0));

        scheduler.Advance(1, 1_mhz);
        EXPECT_EQ(dispatchDelegate.GetInvocationCount(), static_cast<size_t>(1));
        dispatchDelegate.ExpectInvocation(0, SCHEDULER_TASK_TIMER, 1);
        dispatchDelegate.Reset();
    }

    TEST(Scheduler, BatchedTicksAreScheduledBatched) {
        DispatchDelegate dispatchDelegate;
        Scheduler<DispatchDelegate> scheduler(dispatchDelegate);

        scheduler.ScheduleTask(SCHEDULER_TASK_TIMER, 50_usec, 3);
        scheduler.ScheduleTask(SCHEDULER_TASK_RTC, 110_usec, 1);

        scheduler.Advance(109, 1_mhz);
        EXPECT_EQ(dispatchDelegate.GetInvocationCount(), static_cast<size_t>(0));

        scheduler.Advance(1, 1_mhz);
        EXPECT_EQ(dispatchDelegate.GetInvocationCount(), static_cast<size_t>(1));
        dispatchDelegate.ExpectInvocation(0, SCHEDULER_TASK_RTC, 1);
        dispatchDelegate.Reset();

        scheduler.Advance(39, 1_mhz);
        EXPECT_EQ(dispatchDelegate.GetInvocationCount(), static_cast<size_t>(0));

        scheduler.Advance(1, 1_mhz);
        EXPECT_EQ(dispatchDelegate.GetInvocationCount(), static_cast<size_t>(1));
        dispatchDelegate.ExpectInvocation(0, SCHEDULER_TASK_TIMER, 3);
        dispatchDelegate.Reset();
    }

    TEST(Scheduler, UnscheduleRemovesTaskFromTopOfQueue) {
        DispatchDelegate dispatchDelegate;
        Scheduler<DispatchDelegate> scheduler(dispatchDelegate);

        scheduler.ScheduleTask(SCHEDULER_TASK_TIMER, 50_usec, 1);
        scheduler.ScheduleTask(SCHEDULER_TASK_RTC, 110_usec, 1);
        scheduler.ScheduleTask(SCHEDULER_TASK_LCD, 130_usec, 1);

        scheduler.UnscheduleTask(SCHEDULER_TASK_TIMER);

        scheduler.Advance(109, 1_mhz);
        EXPECT_EQ(dispatchDelegate.GetInvocationCount(), static_cast<size_t>(0));

        scheduler.Advance(1, 1_mhz);
        EXPECT_EQ(dispatchDelegate.GetInvocationCount(), static_cast<size_t>(1));
        dispatchDelegate.ExpectInvocation(0, SCHEDULER_TASK_RTC, 1);
        dispatchDelegate.Reset();

        scheduler.Advance(19, 1_mhz);
        EXPECT_EQ(dispatchDelegate.GetInvocationCount(), static_cast<size_t>(0));

        scheduler.Advance(1, 1_mhz);
        EXPECT_EQ(dispatchDelegate.GetInvocationCount(), static_cast<size_t>(1));
        dispatchDelegate.ExpectInvocation(0, SCHEDULER_TASK_LCD, 1);
        dispatchDelegate.Reset();

        scheduler.Advance(89, 1_mhz);
        EXPECT_EQ(dispatchDelegate.GetInvocationCount(), static_cast<size_t>(0));

        scheduler.Advance(1, 1_mhz);
        EXPECT_EQ(dispatchDelegate.GetInvocationCount(), static_cast<size_t>(1));
        dispatchDelegate.ExpectInvocation(0, SCHEDULER_TASK_RTC, 1);
        dispatchDelegate.Reset();
    }

    TEST(Scheduler, UnscheduleRemovesTaskFromMiddleOfQueue) {
        DispatchDelegate dispatchDelegate;
        Scheduler<DispatchDelegate> scheduler(dispatchDelegate);

        scheduler.ScheduleTask(SCHEDULER_TASK_TIMER, 50_usec, 1);
        scheduler.ScheduleTask(SCHEDULER_TASK_RTC, 110_usec, 1);
        scheduler.ScheduleTask(SCHEDULER_TASK_LCD, 130_usec, 1);

        scheduler.UnscheduleTask(SCHEDULER_TASK_RTC);

        scheduler.Advance(49, 1_mhz);
        EXPECT_EQ(dispatchDelegate.GetInvocationCount(), static_cast<size_t>(0));

        scheduler.Advance(1, 1_mhz);
        EXPECT_EQ(dispatchDelegate.GetInvocationCount(), static_cast<size_t>(1));
        dispatchDelegate.ExpectInvocation(0, SCHEDULER_TASK_TIMER, 1);
        dispatchDelegate.Reset();

        scheduler.Advance(49, 1_mhz);
        EXPECT_EQ(dispatchDelegate.GetInvocationCount(), static_cast<size_t>(0));

        scheduler.Advance(1, 1_mhz);
        EXPECT_EQ(dispatchDelegate.GetInvocationCount(), static_cast<size_t>(1));
        dispatchDelegate.ExpectInvocation(0, SCHEDULER_TASK_TIMER, 1);
        dispatchDelegate.Reset();

        scheduler.Advance(29, 1_mhz);
        EXPECT_EQ(dispatchDelegate.GetInvocationCount(), static_cast<size_t>(0));

        scheduler.Advance(1, 1_mhz);
        EXPECT_EQ(dispatchDelegate.GetInvocationCount(), static_cast<size_t>(1));
        dispatchDelegate.ExpectInvocation(0, SCHEDULER_TASK_LCD, 1);
        dispatchDelegate.Reset();
    }

    TEST(Scheduler, UnscheduleRemovesTaskFromEndOfQueue) {
        DispatchDelegate dispatchDelegate;
        Scheduler<DispatchDelegate> scheduler(dispatchDelegate);

        scheduler.ScheduleTask(SCHEDULER_TASK_TIMER, 50_usec, 1);
        scheduler.ScheduleTask(SCHEDULER_TASK_RTC, 110_usec, 1);
        scheduler.ScheduleTask(SCHEDULER_TASK_LCD, 130_usec, 1);

        scheduler.UnscheduleTask(SCHEDULER_TASK_LCD);

        scheduler.Advance(49, 1_mhz);
        EXPECT_EQ(dispatchDelegate.GetInvocationCount(), static_cast<size_t>(0));

        scheduler.Advance(1, 1_mhz);
        EXPECT_EQ(dispatchDelegate.GetInvocationCount(), static_cast<size_t>(1));
        dispatchDelegate.ExpectInvocation(0, SCHEDULER_TASK_TIMER, 1);
        dispatchDelegate.Reset();

        scheduler.Advance(49, 1_mhz);
        EXPECT_EQ(dispatchDelegate.GetInvocationCount(), static_cast<size_t>(0));

        scheduler.Advance(1, 1_mhz);
        EXPECT_EQ(dispatchDelegate.GetInvocationCount(), static_cast<size_t>(1));
        dispatchDelegate.ExpectInvocation(0, SCHEDULER_TASK_TIMER, 1);
        dispatchDelegate.Reset();

        scheduler.Advance(9, 1_mhz);
        EXPECT_EQ(dispatchDelegate.GetInvocationCount(), static_cast<size_t>(0));

        scheduler.Advance(1, 1_mhz);
        EXPECT_EQ(dispatchDelegate.GetInvocationCount(), static_cast<size_t>(1));
        dispatchDelegate.ExpectInvocation(0, SCHEDULER_TASK_RTC, 1);
        dispatchDelegate.Reset();

        scheduler.Advance(39, 1_mhz);
        EXPECT_EQ(dispatchDelegate.GetInvocationCount(), static_cast<size_t>(0));

        scheduler.Advance(1, 1_mhz);
        EXPECT_EQ(dispatchDelegate.GetInvocationCount(), static_cast<size_t>(1));
        dispatchDelegate.ExpectInvocation(0, SCHEDULER_TASK_TIMER, 1);
        dispatchDelegate.Reset();
    }

    TEST(Scheduler, RescheduleTaskAtLeastBatchesOverdueTicks) {
        DispatchDelegate dispatchDelegate;
        Scheduler<DispatchDelegate> scheduler(dispatchDelegate);

        scheduler.ScheduleTask(SCHEDULER_TASK_TIMER, 10_usec, 10);
        scheduler.ScheduleTask(SCHEDULER_TASK_RTC, 55_usec, 1);

        scheduler.Advance(42, 1_mhz);
        EXPECT_EQ(dispatchDelegate.GetInvocationCount(), static_cast<size_t>(0));

        scheduler.RescheduleTaskAtLeast(SCHEDULER_TASK_TIMER, 1);

        scheduler.Advance(1, 1_mhz);
        EXPECT_EQ(dispatchDelegate.GetInvocationCount(), static_cast<size_t>(1));
        dispatchDelegate.ExpectInvocation(0, SCHEDULER_TASK_TIMER, 4);
        dispatchDelegate.Reset();

        scheduler.RescheduleTaskAtLeast(SCHEDULER_TASK_TIMER, 1);

        scheduler.Advance(6, 1_mhz);
        EXPECT_EQ(dispatchDelegate.GetInvocationCount(), static_cast<size_t>(0));

        scheduler.Advance(1, 1_mhz);
        EXPECT_EQ(dispatchDelegate.GetInvocationCount(), static_cast<size_t>(1));
        dispatchDelegate.ExpectInvocation(0, SCHEDULER_TASK_TIMER, 1);
        dispatchDelegate.Reset();

        scheduler.Advance(4, 1_mhz);
        EXPECT_EQ(dispatchDelegate.GetInvocationCount(), static_cast<size_t>(0));

        scheduler.Advance(1, 1_mhz);
        EXPECT_EQ(dispatchDelegate.GetInvocationCount(), static_cast<size_t>(1));
        dispatchDelegate.ExpectInvocation(0, SCHEDULER_TASK_RTC, 1);
        dispatchDelegate.Reset();
    }

    TEST(Scheduler, RescheduleTaskDoesNotBatchOverdueTicks) {
        DispatchDelegate dispatchDelegate;
        Scheduler<DispatchDelegate> scheduler(dispatchDelegate);

        scheduler.ScheduleTask(SCHEDULER_TASK_TIMER, 10_usec, 10);
        scheduler.ScheduleTask(SCHEDULER_TASK_RTC, 55_usec, 1);

        scheduler.Advance(42, 1_mhz);
        EXPECT_EQ(dispatchDelegate.GetInvocationCount(), static_cast<size_t>(0));

        scheduler.RescheduleTask(SCHEDULER_TASK_TIMER, 1);

        scheduler.Advance(1, 1_mhz);
        EXPECT_EQ(dispatchDelegate.GetInvocationCount(), static_cast<size_t>(4));
        dispatchDelegate.ExpectInvocation(0, SCHEDULER_TASK_TIMER, 1);
        dispatchDelegate.ExpectInvocation(1, SCHEDULER_TASK_TIMER, 1);
        dispatchDelegate.ExpectInvocation(2, SCHEDULER_TASK_TIMER, 1);
        dispatchDelegate.ExpectInvocation(3, SCHEDULER_TASK_TIMER, 1);
        dispatchDelegate.Reset();

        scheduler.RescheduleTask(SCHEDULER_TASK_TIMER, 1);

        scheduler.Advance(6, 1_mhz);
        EXPECT_EQ(dispatchDelegate.GetInvocationCount(), static_cast<size_t>(0));

        scheduler.Advance(1, 1_mhz);
        EXPECT_EQ(dispatchDelegate.GetInvocationCount(), static_cast<size_t>(1));
        dispatchDelegate.ExpectInvocation(0, SCHEDULER_TASK_TIMER, 1);
        dispatchDelegate.Reset();

        scheduler.Advance(4, 1_mhz);
        EXPECT_EQ(dispatchDelegate.GetInvocationCount(), static_cast<size_t>(0));

        scheduler.Advance(1, 1_mhz);
        EXPECT_EQ(dispatchDelegate.GetInvocationCount(), static_cast<size_t>(1));
        dispatchDelegate.ExpectInvocation(0, SCHEDULER_TASK_RTC, 1);
        dispatchDelegate.Reset();
    }

    TEST(Scheduler, ReschedulingPrefersRequestedBatchSizeIfThereAreLessOverdueTicks) {
        DispatchDelegate dispatchDelegate;
        Scheduler<DispatchDelegate> scheduler(dispatchDelegate);

        scheduler.ScheduleTask(SCHEDULER_TASK_TIMER, 10_usec, 10);
        scheduler.ScheduleTask(SCHEDULER_TASK_RTC, 55_usec, 1);

        scheduler.Advance(42, 1_mhz);
        EXPECT_EQ(dispatchDelegate.GetInvocationCount(), static_cast<size_t>(0));

        scheduler.RescheduleTask(SCHEDULER_TASK_TIMER, 5);

        scheduler.Advance(7, 1_mhz);
        EXPECT_EQ(dispatchDelegate.GetInvocationCount(), static_cast<size_t>(0));

        scheduler.Advance(1, 1_mhz);
        EXPECT_EQ(dispatchDelegate.GetInvocationCount(), static_cast<size_t>(1));
        dispatchDelegate.ExpectInvocation(0, SCHEDULER_TASK_TIMER, 5);
        dispatchDelegate.Reset();
    }

    TEST(Scheduler, TicksAreBatchedAccordingToDispatcher) {
        class CustomDispatchDelegate : public DispatchDelegate {
           public:
            uint32_t BatchedTicksForInvocation(uint32_t invocationIndex) override {
                return invocations[invocationIndex].taskType == SCHEDULER_TASK_TIMER ? 2 : 1;
            }
        };

        CustomDispatchDelegate dispatchDelegate;
        Scheduler<CustomDispatchDelegate> scheduler(dispatchDelegate);

        scheduler.ScheduleTask(SCHEDULER_TASK_TIMER, 10_usec, 3);
        scheduler.ScheduleTask(SCHEDULER_TASK_RTC, 55_usec, 1);

        scheduler.Advance(29, 1_mhz);
        EXPECT_EQ(dispatchDelegate.GetInvocationCount(), static_cast<size_t>(0));

        scheduler.Advance(1, 1_mhz);
        EXPECT_EQ(dispatchDelegate.GetInvocationCount(), static_cast<size_t>(1));
        dispatchDelegate.ExpectInvocation(0, SCHEDULER_TASK_TIMER, 3);
        dispatchDelegate.Reset();

        scheduler.Advance(19, 1_mhz);
        EXPECT_EQ(dispatchDelegate.GetInvocationCount(), static_cast<size_t>(0));

        scheduler.Advance(1, 1_mhz);
        EXPECT_EQ(dispatchDelegate.GetInvocationCount(), static_cast<size_t>(1));
        dispatchDelegate.ExpectInvocation(0, SCHEDULER_TASK_TIMER, 2);
        dispatchDelegate.Reset();

        scheduler.Advance(4, 1_mhz);
        EXPECT_EQ(dispatchDelegate.GetInvocationCount(), static_cast<size_t>(0));

        scheduler.Advance(1, 1_mhz);
        EXPECT_EQ(dispatchDelegate.GetInvocationCount(), static_cast<size_t>(1));
        dispatchDelegate.ExpectInvocation(0, SCHEDULER_TASK_RTC, 1);
        dispatchDelegate.Reset();

        scheduler.Advance(14, 1_mhz);
        EXPECT_EQ(dispatchDelegate.GetInvocationCount(), static_cast<size_t>(0));

        scheduler.Advance(1, 1_mhz);
        EXPECT_EQ(dispatchDelegate.GetInvocationCount(), static_cast<size_t>(1));
        dispatchDelegate.ExpectInvocation(0, SCHEDULER_TASK_TIMER, 2);
        dispatchDelegate.Reset();
    }

    TEST(Scheduler, ZeroBatchedTicksDisablesTask) {
        class CustomDispatchDelegate : public DispatchDelegate {
           public:
            uint32_t BatchedTicksForInvocation(uint32_t invocationIndex) override {
                return invocations[invocationIndex].taskType == SCHEDULER_TASK_TIMER ? 0 : 1;
            }
        };

        CustomDispatchDelegate dispatchDelegate;
        Scheduler<CustomDispatchDelegate> scheduler(dispatchDelegate);

        scheduler.ScheduleTask(SCHEDULER_TASK_TIMER, 10_usec, 3);
        scheduler.ScheduleTask(SCHEDULER_TASK_RTC, 55_usec, 1);

        scheduler.Advance(29, 1_mhz);
        EXPECT_EQ(dispatchDelegate.GetInvocationCount(), static_cast<size_t>(0));

        scheduler.Advance(1, 1_mhz);
        EXPECT_EQ(dispatchDelegate.GetInvocationCount(), static_cast<size_t>(1));
        dispatchDelegate.ExpectInvocation(0, SCHEDULER_TASK_TIMER, 3);
        dispatchDelegate.Reset();

        scheduler.Advance(24, 1_mhz);
        EXPECT_EQ(dispatchDelegate.GetInvocationCount(), static_cast<size_t>(0));

        scheduler.Advance(1, 1_mhz);
        EXPECT_EQ(dispatchDelegate.GetInvocationCount(), static_cast<size_t>(1));
        dispatchDelegate.ExpectInvocation(0, SCHEDULER_TASK_RTC, 1);
        dispatchDelegate.Reset();

        scheduler.Advance(54, 1_mhz);
        EXPECT_EQ(dispatchDelegate.GetInvocationCount(), static_cast<size_t>(0));

        scheduler.Advance(1, 1_mhz);
        EXPECT_EQ(dispatchDelegate.GetInvocationCount(), static_cast<size_t>(1));
        dispatchDelegate.ExpectInvocation(0, SCHEDULER_TASK_RTC, 1);
        dispatchDelegate.Reset();
    }

    TEST(Scheduler, ReschedulingAnUnscheduledTaskConinuesFromTheLastTheoreticTick) {
        DispatchDelegate dispatchDelegate;
        Scheduler<DispatchDelegate> scheduler(dispatchDelegate);

        scheduler.ScheduleTask(SCHEDULER_TASK_RTC, 50_usec, 1);

        scheduler.Advance(49, 1_mhz);
        EXPECT_EQ(dispatchDelegate.GetInvocationCount(), static_cast<size_t>(0));

        scheduler.Advance(1, 1_mhz);
        EXPECT_EQ(dispatchDelegate.GetInvocationCount(), static_cast<size_t>(1));
        dispatchDelegate.ExpectInvocation(0, SCHEDULER_TASK_RTC, 1);
        dispatchDelegate.Reset();

        scheduler.UnscheduleTask(SCHEDULER_TASK_RTC);

        scheduler.Advance(55, 1_mhz);
        EXPECT_EQ(dispatchDelegate.GetInvocationCount(), static_cast<size_t>(0));

        scheduler.RescheduleTask(SCHEDULER_TASK_RTC, 1);

        scheduler.Advance(44, 1_mhz);
        EXPECT_EQ(dispatchDelegate.GetInvocationCount(), static_cast<size_t>(0));

        scheduler.Advance(1, 1_mhz);
        EXPECT_EQ(dispatchDelegate.GetInvocationCount(), static_cast<size_t>(1));
        dispatchDelegate.ExpectInvocation(0, SCHEDULER_TASK_RTC, 1);
        dispatchDelegate.Reset();
    }

    TEST(Scheduler, ReschedulingDropsOverdueTicksOnBatchSizeZero) {
        DispatchDelegate dispatchDelegate;
        Scheduler<DispatchDelegate> scheduler(dispatchDelegate);

        scheduler.ScheduleTask(SCHEDULER_TASK_TIMER, 10_usec, 10);
        scheduler.ScheduleTask(SCHEDULER_TASK_RTC, 55_usec, 1);

        scheduler.Advance(42, 1_mhz);
        EXPECT_EQ(dispatchDelegate.GetInvocationCount(), static_cast<size_t>(0));

        scheduler.RescheduleTask(SCHEDULER_TASK_TIMER, 0);

        scheduler.Advance(12, 1_mhz);
        EXPECT_EQ(dispatchDelegate.GetInvocationCount(), static_cast<size_t>(0));

        scheduler.Advance(1, 1_mhz);
        EXPECT_EQ(dispatchDelegate.GetInvocationCount(), static_cast<size_t>(1));
        dispatchDelegate.ExpectInvocation(0, SCHEDULER_TASK_RTC, 1);
        dispatchDelegate.Reset();
    }

    TEST(Scheduler, AdvanceHonorsTheBatchSizeReturnedByDelegate) {
        DispatchDelegate dispatchDelegate;
        Scheduler<DispatchDelegate> scheduler(dispatchDelegate);

        scheduler.ScheduleTask(SCHEDULER_TASK_TIMER, 50_usec, 1);
        scheduler.ScheduleTask(SCHEDULER_TASK_RTC, 110_usec, 1);
        scheduler.ScheduleTask(SCHEDULER_TASK_PCM, 70_usec, 2);

        scheduler.Advance(160, 1_mhz);
        EXPECT_EQ(dispatchDelegate.GetInvocationCount(), static_cast<size_t>(5));
        dispatchDelegate.ExpectInvocation(0, SCHEDULER_TASK_TIMER, 1);
        dispatchDelegate.ExpectInvocation(1, SCHEDULER_TASK_TIMER, 1);
        dispatchDelegate.ExpectInvocation(2, SCHEDULER_TASK_RTC, 1);
        dispatchDelegate.ExpectInvocation(3, SCHEDULER_TASK_PCM, 2);
        dispatchDelegate.ExpectInvocation(4, SCHEDULER_TASK_TIMER, 1);
    }

}  // namespace
