#include "mesh_factory.h"

#include "../logging/logger.h"
#include "../renderer/buffer.h"
#include <iostream>
#include <stdexcept>
#include <tiny_obj_loader.h>
#include <utility>

// Mesh::Mesh(vk::raii::Buffer buffer, vk::DeviceSize offset): offset(offset)
// {
//     this->buffer = std::move(buffer);
// }

Mesh build_mesh(vk::raii::PhysicalDevice& physicalDevice, vk::raii::Device& logicalDevice, vk::raii::CommandPool& commandPool, vk::raii::Queue& queue, const char* filename)
{
    Logger* logger = Logger::get_logger();

    std::vector<Vertex> vertices;
    std::vector<uint32_t> indices;
    std::unordered_map<Vertex, uint32_t> uniqueVertices{};

    tinyobj::attrib_t attrib;
    std::vector<tinyobj::shape_t> shapes;
    std::vector<tinyobj::material_t> materials;
    std::string warn, err;

    logger->print("Loading model \"" + std::string(filename) + "\"");

    if(!tinyobj::LoadObj(&attrib, &shapes, &materials, &warn, &err, filename))
    {
        std::string message = "Failed to load model \"" + std::string(filename) + "\": " + warn + err;
        logger->print_error(message);
        throw std::runtime_error(message);
    }

    for(const tinyobj::shape_t& shape: shapes)
    {
        for(const tinyobj::index_t& index: shape.mesh.indices)
        {
            Vertex vertex{};

            vertex.pos = {
                attrib.vertices[3 * index.vertex_index + 0],
                attrib.vertices[3 * index.vertex_index + 1],
                attrib.vertices[3 * index.vertex_index + 2]
            };

            vertex.texCoord = {
                attrib.texcoords[2 * index.texcoord_index + 0],
                1.0f - attrib.texcoords[2 * index.texcoord_index + 1]
            };

            vertex.color = {1.0f, 1.0f, 1.0f};

            auto [it, inserted] = uniqueVertices.insert({vertex, static_cast<uint32_t>(vertices.size())});

            if(inserted)
                vertices.push_back(vertex);

            indices.push_back(it->second);
        }
    }

    Mesh mesh;
    mesh.vertexCount = vertices.size();
    mesh.indexCount = indices.size();

    //Create Vertex Buffer
    //Create the staging buffer visible to the CPU and GPU
    vk::DeviceSize vertexBufferSize = sizeof(vertices[0]) * vertices.size();
    auto [vertexStagingBuffer, vertexStagingMemory] = 
        create_buffer(physicalDevice, logicalDevice, vertexBufferSize, vk::BufferUsageFlagBits::eTransferSrc, vk::MemoryPropertyFlagBits::eHostVisible | vk::MemoryPropertyFlagBits::eHostCoherent);

    void *vertexDataStaging = vertexStagingMemory.mapMemory(0, vertexBufferSize);
    memcpy(vertexDataStaging, vertices.data(), vertexBufferSize);
    vertexStagingMemory.unmapMemory();

    //Create the vertex buffer only visible to the GPU but much more optimized for rendering

    std::tie(mesh.vertexBuffer, mesh.vertexBufferMemory) = 
        create_buffer(physicalDevice, logicalDevice, vertexBufferSize, vk::BufferUsageFlagBits::eVertexBuffer | vk::BufferUsageFlagBits::eTransferDst, vk::MemoryPropertyFlagBits::eDeviceLocal);
    
    copy_buffer(logicalDevice, vertexStagingBuffer, mesh.vertexBuffer, vertexBufferSize, commandPool, queue);

    //Create Index Buffer
    vk::DeviceSize indexBufferSize = sizeof(indices[0]) * indices.size();
    auto [indexStagingBuffer, indexStagingBufferMemory] = 
        create_buffer(physicalDevice, logicalDevice, indexBufferSize, vk::BufferUsageFlagBits::eTransferSrc, vk::MemoryPropertyFlagBits::eHostVisible | vk::MemoryPropertyFlagBits::eHostCoherent);

    void* indexDataStaging = indexStagingBufferMemory.mapMemory(0, indexBufferSize);
    memcpy(indexDataStaging, indices.data(), indexBufferSize);
    indexStagingBufferMemory.unmapMemory();

    std::tie(mesh.indexBuffer, mesh.indexBufferMemory) = 
        create_buffer(physicalDevice, logicalDevice, indexBufferSize, vk::BufferUsageFlagBits::eIndexBuffer | vk::BufferUsageFlagBits::eTransferDst, vk::MemoryPropertyFlagBits::eDeviceLocal);

    copy_buffer(logicalDevice, indexStagingBuffer, mesh.indexBuffer, indexBufferSize, commandPool, queue);

    std::stringstream lineBuilder;
    lineBuilder << "Created mesh with " << vertices.size() << " vertices";
	logger->print(lineBuilder.str());

    return mesh;
}