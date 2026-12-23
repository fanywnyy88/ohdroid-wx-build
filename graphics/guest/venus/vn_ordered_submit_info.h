/* SPDX-License-Identifier: MIT */
#ifndef VN_ORDERED_SUBMIT_INFO_H
#define VN_ORDERED_SUBMIT_INFO_H

#include <stdbool.h>
#include <vulkan/vulkan.h>

static inline bool
vn_ordered_legacy_chain(const VkSubmitInfo *legacy,
                        const VkTimelineSemaphoreSubmitInfo **timeline)
{
   *timeline = NULL;
   for (const VkBaseInStructure *info = legacy->pNext; info; info = info->pNext) {
      switch (info->sType) {
      case VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO:
         *timeline = (const void *)info;
         break;
      case VK_STRUCTURE_TYPE_DEVICE_GROUP_SUBMIT_INFO: {
         /* The caller has already restricted execution to a single device.
          * Explicit device zero is equivalent to the implicit selection. */
         const VkDeviceGroupSubmitInfo *group = (const void *)info;
         if (group->waitSemaphoreCount != legacy->waitSemaphoreCount ||
             group->commandBufferCount != legacy->commandBufferCount ||
             group->signalSemaphoreCount != legacy->signalSemaphoreCount)
            return false;
         for (uint32_t i = 0; i < group->waitSemaphoreCount; ++i) {
            if (group->pWaitSemaphoreDeviceIndices[i] != 0)
               return false;
         }
         for (uint32_t i = 0; i < group->commandBufferCount; ++i) {
            if (group->pCommandBufferDeviceMasks[i] != 1)
               return false;
         }
         for (uint32_t i = 0; i < group->signalSemaphoreCount; ++i) {
            if (group->pSignalSemaphoreDeviceIndices[i] != 0)
               return false;
         }
         break;
      }
      case VK_STRUCTURE_TYPE_PROTECTED_SUBMIT_INFO: {
         const VkProtectedSubmitInfo *protection = (const void *)info;
         if (protection->protectedSubmit)
            return false;
         break;
      }
      default:
         return false;
      }
   }
   return true;
}

static inline VkSubmitInfo2
vn_ordered_legacy_info(const VkSubmitInfo *legacy, const VkTimelineSemaphoreSubmitInfo *timeline,
                       VkSemaphoreSubmitInfo *waits, VkCommandBufferSubmitInfo *commands,
                       VkSemaphoreSubmitInfo *signals)
{
   for (uint32_t i = 0; i < legacy->waitSemaphoreCount; ++i) {
      waits[i] = (VkSemaphoreSubmitInfo){
         .sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO,
         .semaphore = legacy->pWaitSemaphores[i],
         .value = timeline && i < timeline->waitSemaphoreValueCount ? timeline->pWaitSemaphoreValues[i] : 0,
         .stageMask = legacy->pWaitDstStageMask[i],
      };
   }
   for (uint32_t i = 0; i < legacy->commandBufferCount; ++i) {
      commands[i] = (VkCommandBufferSubmitInfo){
         .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO,
         .commandBuffer = legacy->pCommandBuffers[i],
      };
   }
   for (uint32_t i = 0; i < legacy->signalSemaphoreCount; ++i) {
      signals[i] = (VkSemaphoreSubmitInfo){
         .sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO,
         .semaphore = legacy->pSignalSemaphores[i],
         .value = timeline && i < timeline->signalSemaphoreValueCount ? timeline->pSignalSemaphoreValues[i] : 0,
         .stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
      };
   }
   return (VkSubmitInfo2){
      .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2,
      .waitSemaphoreInfoCount = legacy->waitSemaphoreCount,
      .pWaitSemaphoreInfos = waits,
      .commandBufferInfoCount = legacy->commandBufferCount,
      .pCommandBufferInfos = commands,
      .signalSemaphoreInfoCount = legacy->signalSemaphoreCount,
      .pSignalSemaphoreInfos = signals,
   };
}

static inline bool
vn_ordered_waits_whole_batch(const VkSubmitInfo2 *batch)
{
   const VkPipelineStageFlags2 stages = VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT | VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
   for (uint32_t i = 0; i < batch->waitSemaphoreInfoCount; ++i) {
      if (!(batch->pWaitSemaphoreInfos[i].stageMask & stages))
         return false;
   }
   return true;
}

static inline bool
vn_ordered_signals_end_batch(const VkSubmitInfo2 *batch)
{
   const VkPipelineStageFlags2 stages = VK_PIPELINE_STAGE_2_BOTTOM_OF_PIPE_BIT | VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
   for (uint32_t i = 0; i < batch->signalSemaphoreInfoCount; ++i) {
      if (!(batch->pSignalSemaphoreInfos[i].stageMask & stages))
         return false;
   }
   return true;
}

static inline VkSubmitInfo2
vn_ordered_submit_prefix(const VkSubmitInfo2 *batch, uint32_t prefix_count)
{
   VkSubmitInfo2 prefix = *batch;
   prefix.commandBufferInfoCount = prefix_count;
   prefix.signalSemaphoreInfoCount = 0;
   prefix.pSignalSemaphoreInfos = NULL;
   return prefix;
}

static inline VkSubmitInfo2
vn_ordered_submit_suffix(const VkSubmitInfo2 *batch, uint32_t prefix_count)
{
   VkSubmitInfo2 suffix = *batch;
   suffix.waitSemaphoreInfoCount = 0;
   suffix.pWaitSemaphoreInfos = NULL;
   suffix.commandBufferInfoCount -= prefix_count;
   suffix.pCommandBufferInfos += prefix_count;
   return suffix;
}

#endif
