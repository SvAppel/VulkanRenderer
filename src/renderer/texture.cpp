#include "texture.h"
#define STB_IMAGE_IMPLEMENTATION
#include <stb_image.h>

#include "image.h"
#include "descriptors.h"
#include "buffer.h"
#include "command.h"
#include "../logging/logger.h"

Texture::Texture(
    vk::raii::PhysicalDevice& physicalDevice,
    vk::raii::Device& logicalDevice,
    vk::raii::CommandPool& commandPool,
    vk::raii::Queue& queue,
    vk::raii::DescriptorSetLayout& descriptorSetLayout,
    vk::raii::DescriptorPool& descriptorPool,
    const char* filename):
    physicalDevice(physicalDevice), logicalDevice(logicalDevice), 
    commandPool(commandPool), queue(queue), descriptorSetLayout(descriptorSetLayout), descriptorPool(descriptorPool), filename(filename)
{
    load();

    image = make_image(logicalDevice, static_cast<uint32_t>(width), static_cast<uint32_t>(height), mipLevels, 
        vk::Format::eR8G8B8A8Unorm, vk::ImageTiling::eOptimal, 
        vk::ImageUsageFlagBits::eTransferSrc | vk::ImageUsageFlagBits::eTransferDst | vk::ImageUsageFlagBits::eSampled, vk::MemoryPropertyFlagBits::eDeviceLocal);
    imageMemory = make_image_memory(physicalDevice, logicalDevice, vk::MemoryPropertyFlagBits::eDeviceLocal, image);
    
    populate();

    imageView = make_image_view(logicalDevice, image, vk::Format::eR8G8B8A8Unorm, vk::ImageAspectFlagBits::eColor, mipLevels);
    
    make_sampler();

    make_descriptor_set();
}

void Texture::use(vk::raii::CommandBuffer& commandBuffer, vk::raii::PipelineLayout& piplineLayout)
{
    commandBuffer.bindDescriptorSets(vk::PipelineBindPoint::eGraphics, piplineLayout, 1, *descriptorSet, nullptr);
}

void Texture::load()
{
    Logger* logger = Logger::get_logger();
    std::stringstream lineBuilder;

    pixels = stbi_load(filename, &width, &height, &channels, STBI_rgb_alpha);

    if(!pixels)
    {
        lineBuilder << "Failed to load texture: " << filename;
        logger->print_error(lineBuilder.str());
        return;
    }

    // Calculate number of possible mipmaps
    mipLevels = static_cast<uint32_t>(std::floor(std::log2(std::max(width, height)))) + 1;
}

void Texture::populate()
{
    vk::DeviceSize stagingBufferSize = width * height * STBI_rgb_alpha;
    auto[stagingBuffer, stagingMemory] = 
        create_buffer(physicalDevice, logicalDevice, stagingBufferSize, vk::BufferUsageFlagBits::eTransferSrc, vk::MemoryPropertyFlagBits::eHostCoherent | vk::MemoryPropertyFlagBits::eHostVisible);
    
    void* writeLocation = stagingMemory.mapMemory(0, stagingBufferSize);
    memcpy(writeLocation, pixels, stagingBufferSize);
    stagingMemory.unmapMemory();
    
    stbi_image_free(pixels);

    vk::raii::CommandBuffer commandBuffer = begin_single_time_commands(logicalDevice, commandPool);
    transition_image_layout
    (
        commandBuffer, image,
        vk::ImageLayout::eUndefined, vk::ImageLayout::eTransferDstOptimal,
        vk::AccessFlagBits2::eNone, vk::AccessFlagBits2::eTransferWrite,
        vk::PipelineStageFlagBits2::eHost, vk::PipelineStageFlagBits2::eTransfer,
        vk::ImageAspectFlagBits::eColor, mipLevels
    );

    copy_buffer_to_image(commandBuffer, stagingBuffer, image, width, height);
    generate_mipmaps(commandBuffer, image, vk::Format::eR8G8B8A8Srgb, width, height, mipLevels);

    //Commented out for mipmap creation
    // transition_image_layout
    // (
    //     commandBuffer, image,
    //     vk::ImageLayout::eTransferDstOptimal, vk::ImageLayout::eShaderReadOnlyOptimal,
    //     vk::AccessFlagBits2::eTransferWrite, vk::AccessFlagBits2::eShaderRead,
    //     vk::PipelineStageFlagBits2::eTransfer, vk::PipelineStageFlagBits2::eFragmentShader,
    //     vk::ImageAspectFlagBits::eColor, mipLevels
    // );
    end_single_time_commands(std::move(commandBuffer),queue);
}

void Texture::make_sampler()
{
    Logger* logger = Logger::get_logger();
    vk::PhysicalDeviceProperties properties = physicalDevice.getProperties();
    vk::SamplerCreateInfo samplerInfo
    {
        .magFilter = vk::Filter::eLinear,
        .minFilter = vk::Filter::eLinear,
        .mipmapMode = vk::SamplerMipmapMode::eLinear,
        .addressModeU = vk::SamplerAddressMode::eRepeat,
        .addressModeV = vk::SamplerAddressMode::eRepeat,
        .addressModeW = vk::SamplerAddressMode::eRepeat,
        .mipLodBias = 0.0f,
        .anisotropyEnable = true,
        .maxAnisotropy = properties.limits.maxSamplerAnisotropy,
        .compareEnable = false,
        .compareOp = vk::CompareOp::eAlways,
        .minLod = 0.0f,
        .maxLod = vk::LodClampNone
    };
    samplerInfo.borderColor = vk::BorderColor::eIntOpaqueBlack;
    samplerInfo.unnormalizedCoordinates = vk::False;

    sampler = vk::raii::Sampler(logicalDevice, samplerInfo);

    logger->print("Successfully created texture sampler.");
}

void Texture::make_descriptor_set()
{
    DescriptorManager descriptorManager = DescriptorManager(logicalDevice);
    descriptorSet = descriptorManager.allocate_descriptor_set(descriptorPool, descriptorSetLayout);

    vk::DescriptorImageInfo imageDescriptor 
    {
        .sampler = sampler,
        .imageView = imageView,
        .imageLayout = vk::ImageLayout::eShaderReadOnlyOptimal
    };

    vk::WriteDescriptorSet descriptorWrite
    {
        .dstSet = descriptorSet,
        .dstBinding = 0,
        .dstArrayElement = 0,
        .descriptorCount = 1,
        .descriptorType = vk::DescriptorType::eCombinedImageSampler,
        .pImageInfo = &imageDescriptor
    };

    logicalDevice.updateDescriptorSets(descriptorWrite, {});
}

void Texture::generate_mipmaps(vk::raii::CommandBuffer &commandBuffer, vk::raii::Image &image, vk::Format format, int32_t textureWidth, int32_t textureHeight, uint32_t mipLevels)
{
    Logger* logger = Logger::get_logger();

    vk::FormatProperties formatProperties = physicalDevice.getFormatProperties(format);

    if(!(formatProperties.linearTilingFeatures & vk::FormatFeatureFlagBits::eSampledImageFilterLinear))
    {
        logger->print_error("Texture image format does not support linear blitting!");
    }

    vk::ImageSubresourceRange access
    {
        .aspectMask = vk::ImageAspectFlagBits::eColor,
        .levelCount = 1,
        .layerCount = 1
    };

    vk::ImageMemoryBarrier2 barrier
    {
        .srcStageMask = vk::PipelineStageFlagBits2::eTransfer,
        .srcAccessMask = vk::AccessFlagBits2::eTransferWrite,
        .dstStageMask = vk::PipelineStageFlagBits2::eTransfer,
        .dstAccessMask = vk::AccessFlagBits2::eTransferRead,
        .oldLayout = vk::ImageLayout::eTransferDstOptimal,
        .newLayout = vk::ImageLayout::eTransferSrcOptimal,
        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .image = image,
        .subresourceRange = access
    };

    vk::DependencyInfo dependencyInfo
    {
        .dependencyFlags = {},
        .imageMemoryBarrierCount = 1,
        .pImageMemoryBarriers = &barrier
    };
    
    int32_t mipWidth = textureWidth;
    int32_t mipHeight = textureHeight;

    for(uint32_t i = 1; i < mipLevels; i++)
    {
        barrier.subresourceRange.baseMipLevel = i - 1;

        commandBuffer.pipelineBarrier2(dependencyInfo);

        vk::ImageSubresourceLayers srcResource = 
        {
            .aspectMask = vk::ImageAspectFlagBits::eColor,
            .mipLevel = i - 1,
            .layerCount = 1
        };

        vk::ImageSubresourceLayers dstResource = 
        {
            .aspectMask = vk::ImageAspectFlagBits::eColor,
            .mipLevel = i,
            .layerCount = 1
        };

        vk::ImageBlit2 blit = 
        {
            .srcSubresource = srcResource,
            .srcOffsets = std::array<vk::Offset3D, 2>({{}, {mipWidth, mipHeight, 1}}),
            .dstSubresource = dstResource,
            .dstOffsets = std::array<vk::Offset3D, 2>({{}, {1 < mipWidth ? mipWidth/2 : 1, 1 < mipHeight ? mipHeight/2 : 1, 1}})
        };

        vk::BlitImageInfo2 blitInfo
        {
            .srcImage = image,
            .srcImageLayout = vk::ImageLayout::eTransferSrcOptimal,
            .dstImage = image,
            .dstImageLayout = vk::ImageLayout::eTransferDstOptimal,
            .regionCount = 1,
            .pRegions = &blit,
            .filter = vk::Filter::eLinear
        };
        commandBuffer.blitImage2(blitInfo);

        barrier.oldLayout = vk::ImageLayout::eTransferSrcOptimal;
        barrier.newLayout = vk::ImageLayout::eShaderReadOnlyOptimal;
        barrier.srcAccessMask = vk::AccessFlagBits2::eTransferRead;
        barrier.dstAccessMask = vk::AccessFlagBits2::eShaderRead;
        barrier.srcStageMask = vk::PipelineStageFlagBits2::eTransfer;
        barrier.dstStageMask = vk::PipelineStageFlagBits2::eFragmentShader;
        commandBuffer.pipelineBarrier2(dependencyInfo);

        if(1 < mipWidth)
            mipWidth /= 2;
        if(1 < mipHeight)
            mipHeight /= 2;
    }

    barrier.subresourceRange.baseMipLevel = mipLevels - 1;
    barrier.oldLayout = vk::ImageLayout::eTransferDstOptimal;
    barrier.newLayout = vk::ImageLayout::eShaderReadOnlyOptimal;
    barrier.srcAccessMask = vk::AccessFlagBits2::eTransferWrite;
    barrier.dstAccessMask = vk::AccessFlagBits2::eShaderRead;
    barrier.srcStageMask = vk::PipelineStageFlagBits2::eTransfer;
    barrier.dstStageMask = vk::PipelineStageFlagBits2::eFragmentShader;
    commandBuffer.pipelineBarrier2(dependencyInfo);
}
