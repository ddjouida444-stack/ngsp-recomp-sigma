// Compara a ampliação FSR antiga e a nova (escala + nitidez, como up::aplicar do gxm_vk.cpp) na mesma imagem.
//   fsr_cmp <entrada.ppm> <saida_w> <saida_h> <nitidez 0..1> <velho_escala.spv> <velho_nitidez.spv> <novo_escala.spv> <novo_nitidez.spv> [saida_prefixo]
#include <vulkan/vulkan.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cmath>
#include <vector>
#include <string>

#define VK(x) do { VkResult r_ = (x); if (r_ != VK_SUCCESS) { std::fprintf(stderr, "%s = %d (linha %d)\n", #x, (int)r_, __LINE__); std::exit(1); } } while (0)

static VkDevice dev; static VkPhysicalDevice phys; static VkQueue q; static uint32_t qf = 0;
static VkCommandPool pool;

static std::vector<uint8_t> le(const char *p) {
    FILE *f = std::fopen(p, "rb"); if (!f) { std::fprintf(stderr, "não abre %s\n", p); std::exit(1); }
    std::fseek(f, 0, SEEK_END); long n = std::ftell(f); std::fseek(f, 0, SEEK_SET);
    std::vector<uint8_t> v((size_t)n); std::fread(v.data(), 1, (size_t)n, f); std::fclose(f); return v;
}
static uint32_t mem_tipo(uint32_t bits, VkMemoryPropertyFlags fl) {
    VkPhysicalDeviceMemoryProperties mp; vkGetPhysicalDeviceMemoryProperties(phys, &mp);
    for (uint32_t i = 0; i < mp.memoryTypeCount; i++) if ((bits >> i & 1) && (mp.memoryTypes[i].propertyFlags & fl) == fl) return i;
    std::fprintf(stderr, "sem memória\n"); std::exit(1);
}
struct Img { VkImage img; VkDeviceMemory mem; VkImageView view; uint32_t w, h; };
static Img imagem(uint32_t w, uint32_t h, VkImageUsageFlags u) {
    Img m{}; m.w = w, m.h = h;
    VkImageCreateInfo ci{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO}; ci.imageType = VK_IMAGE_TYPE_2D; ci.format = VK_FORMAT_R8G8B8A8_UNORM;
    ci.extent = {w, h, 1}; ci.mipLevels = 1; ci.arrayLayers = 1; ci.samples = VK_SAMPLE_COUNT_1_BIT; ci.tiling = VK_IMAGE_TILING_OPTIMAL; ci.usage = u;
    VK(vkCreateImage(dev, &ci, nullptr, &m.img));
    VkMemoryRequirements r; vkGetImageMemoryRequirements(dev, m.img, &r);
    VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO}; ai.allocationSize = r.size; ai.memoryTypeIndex = mem_tipo(r.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    VK(vkAllocateMemory(dev, &ai, nullptr, &m.mem)); VK(vkBindImageMemory(dev, m.img, m.mem, 0));
    VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO}; vi.image = m.img; vi.viewType = VK_IMAGE_VIEW_TYPE_2D; vi.format = ci.format;
    vi.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}; VK(vkCreateImageView(dev, &vi, nullptr, &m.view));
    return m;
}
struct Buf { VkBuffer b; VkDeviceMemory mem; void *map; };
static Buf buffer(VkDeviceSize n) {
    Buf b{}; VkBufferCreateInfo ci{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO}; ci.size = n; ci.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    VK(vkCreateBuffer(dev, &ci, nullptr, &b.b)); VkMemoryRequirements r; vkGetBufferMemoryRequirements(dev, b.b, &r);
    VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO}; ai.allocationSize = r.size;
    ai.memoryTypeIndex = mem_tipo(r.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    VK(vkAllocateMemory(dev, &ai, nullptr, &b.mem)); VK(vkBindBufferMemory(dev, b.b, b.mem, 0)); VK(vkMapMemory(dev, b.mem, 0, n, 0, &b.map)); return b;
}
static void barreira(VkCommandBuffer c, VkImage i, VkImageLayout de, VkImageLayout para) {
    VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER}; b.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT; b.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
    b.oldLayout = de; b.newLayout = para; b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED; b.image = i; b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    vkCmdPipelineBarrier(c, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr, 0, nullptr, 1, &b);
}
static VkCommandBuffer comeca() {
    VkCommandBufferAllocateInfo ai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO}; ai.commandPool = pool; ai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY; ai.commandBufferCount = 1;
    VkCommandBuffer c; VK(vkAllocateCommandBuffers(dev, &ai, &c)); VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO}; VK(vkBeginCommandBuffer(c, &bi)); return c;
}
static void termina(VkCommandBuffer c) {
    VK(vkEndCommandBuffer(c)); VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO}; si.commandBufferCount = 1; si.pCommandBuffers = &c;
    VK(vkQueueSubmit(q, 1, &si, VK_NULL_HANDLE)); VK(vkQueueWaitIdle(q)); vkFreeCommandBuffers(dev, pool, 1, &c);
}
struct Push { float in_w, in_h, out_w, out_h, nitidez; };
struct Par { VkPipeline p[2]; VkPipelineLayout l[2]; VkDescriptorSetLayout d[2]; };
static Par pipes(const char *esc, const char *nit) {
    Par P{};
    const char *arq[2] = {esc, nit};
    for (int i = 0; i < 2; i++) {
        VkDescriptorSetLayoutBinding b[2]{};
        for (int k = 0; k < 2; k++) { b[k].binding = k; b[k].descriptorCount = 1; b[k].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
            b[k].descriptorType = (i == 0 && k == 0) ? VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER : VK_DESCRIPTOR_TYPE_STORAGE_IMAGE; }
        VkDescriptorSetLayoutCreateInfo dl{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO}; dl.bindingCount = 2; dl.pBindings = b; VK(vkCreateDescriptorSetLayout(dev, &dl, nullptr, &P.d[i]));
        VkPushConstantRange pr{VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(Push)};
        VkPipelineLayoutCreateInfo pl{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO}; pl.setLayoutCount = 1; pl.pSetLayouts = &P.d[i]; pl.pushConstantRangeCount = 1; pl.pPushConstantRanges = &pr;
        VK(vkCreatePipelineLayout(dev, &pl, nullptr, &P.l[i]));
        std::vector<uint8_t> code = le(arq[i]);
        VkShaderModuleCreateInfo mi{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO}; mi.codeSize = code.size(); mi.pCode = (const uint32_t *)code.data();
        VkShaderModule m; VK(vkCreateShaderModule(dev, &mi, nullptr, &m));
        VkComputePipelineCreateInfo ci{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO}; ci.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO};
        ci.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT; ci.stage.module = m; ci.stage.pName = "main"; ci.layout = P.l[i];
        VK(vkCreateComputePipelines(dev, VK_NULL_HANDLE, 1, &ci, nullptr, &P.p[i]));
    }
    return P;
}

int main(int argc, char **argv) {
    if (argc < 9) { std::fprintf(stderr, "uso: veja o topo do arquivo\n"); return 2; }
    const uint32_t W = (uint32_t)std::atoi(argv[2]), H = (uint32_t)std::atoi(argv[3]); const float nit = (float)std::atof(argv[4]);
    // PPM P6
    std::vector<uint8_t> ppm = le(argv[1]); uint32_t iw = 0, ih = 0, mx = 0; int off = 0;
    std::sscanf((const char *)ppm.data(), "P6 %u %u %u%n", &iw, &ih, &mx, &off); off++;
    std::vector<uint8_t> rgba((size_t)iw * ih * 4);
    for (size_t i = 0; i < (size_t)iw * ih; i++) rgba[i * 4] = ppm[off + i * 3], rgba[i * 4 + 1] = ppm[off + i * 3 + 1], rgba[i * 4 + 2] = ppm[off + i * 3 + 2], rgba[i * 4 + 3] = 255;

    VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO}; app.apiVersion = VK_API_VERSION_1_1;
    VkInstanceCreateInfo ic{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO}; ic.pApplicationInfo = &app;
    const char *val = "VK_LAYER_KHRONOS_validation"; if (getenv("VALIDA")) ic.enabledLayerCount = 1, ic.ppEnabledLayerNames = &val;
    VkInstance inst; VK(vkCreateInstance(&ic, nullptr, &inst));
    uint32_t n = 1; VK(vkEnumeratePhysicalDevices(inst, &n, &phys) == VK_INCOMPLETE ? VK_SUCCESS : VK_SUCCESS);
    VkPhysicalDeviceProperties pp; vkGetPhysicalDeviceProperties(phys, &pp); std::printf("GPU: %s\n", pp.deviceName);
    uint32_t nq = 0; vkGetPhysicalDeviceQueueFamilyProperties(phys, &nq, nullptr); std::vector<VkQueueFamilyProperties> qs(nq); vkGetPhysicalDeviceQueueFamilyProperties(phys, &nq, qs.data());
    for (uint32_t i = 0; i < nq; i++) if (qs[i].queueFlags & VK_QUEUE_COMPUTE_BIT) { qf = i; break; }
    float pr = 1; VkDeviceQueueCreateInfo qi{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO}; qi.queueFamilyIndex = qf; qi.queueCount = 1; qi.pQueuePriorities = &pr;
    VkDeviceCreateInfo dc{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO}; dc.queueCreateInfoCount = 1; dc.pQueueCreateInfos = &qi; VK(vkCreateDevice(phys, &dc, nullptr, &dev));
    vkGetDeviceQueue(dev, qf, 0, &q);
    VkCommandPoolCreateInfo pc{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO}; pc.queueFamilyIndex = qf; VK(vkCreateCommandPool(dev, &pc, nullptr, &pool));

    Img src = imagem(iw, ih, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT);
    Img a = imagem(W, H, VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT), b = imagem(W, H, VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT);
    Buf up = buffer(rgba.size()), down = buffer((VkDeviceSize)W * H * 4);
    std::memcpy(up.map, rgba.data(), rgba.size());
    VkSamplerCreateInfo si{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO}; si.magFilter = si.minFilter = VK_FILTER_NEAREST;
    si.addressModeU = si.addressModeV = si.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE; VkSampler smp; VK(vkCreateSampler(dev, &si, nullptr, &smp));
    {
        VkCommandBuffer c = comeca(); barreira(c, src.img, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
        VkBufferImageCopy r{}; r.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}; r.imageExtent = {iw, ih, 1};
        vkCmdCopyBufferToImage(c, up.b, src.img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &r);
        barreira(c, src.img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        barreira(c, a.img, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL); barreira(c, b.img, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL);
        termina(c);
    }
    VkDescriptorPoolSize ps[2] = {{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 4}, {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 12}};
    VkDescriptorPoolCreateInfo dp{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO}; dp.maxSets = 8; dp.poolSizeCount = 2; dp.pPoolSizes = ps; VkDescriptorPool dpool; VK(vkCreateDescriptorPool(dev, &dp, nullptr, &dpool));
    VkQueryPoolCreateInfo qpc{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO}; qpc.queryType = VK_QUERY_TYPE_TIMESTAMP; qpc.queryCount = 2; VkQueryPool qp; VK(vkCreateQueryPool(dev, &qpc, nullptr, &qp));

    std::vector<uint8_t> res[2];
    double ms[2] = {};
    for (int v = 0; v < 2; v++) {
        Par P = pipes(argv[5 + v * 2], argv[6 + v * 2]);
        VkDescriptorSet set[2]; VkDescriptorSetAllocateInfo da{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO}; da.descriptorPool = dpool; da.descriptorSetCount = 2; da.pSetLayouts = P.d;
        VK(vkAllocateDescriptorSets(dev, &da, set));
        VkDescriptorImageInfo ii[4] = {{smp, src.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL}, {VK_NULL_HANDLE, a.view, VK_IMAGE_LAYOUT_GENERAL},
                                       {VK_NULL_HANDLE, a.view, VK_IMAGE_LAYOUT_GENERAL}, {VK_NULL_HANDLE, b.view, VK_IMAGE_LAYOUT_GENERAL}};
        VkWriteDescriptorSet wr[4]{};
        for (int k = 0; k < 4; k++) { wr[k].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET; wr[k].dstSet = set[k / 2]; wr[k].dstBinding = k % 2; wr[k].descriptorCount = 1;
            wr[k].descriptorType = k == 0 ? VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER : VK_DESCRIPTOR_TYPE_STORAGE_IMAGE; wr[k].pImageInfo = &ii[k]; }
        vkUpdateDescriptorSets(dev, 4, wr, 0, nullptr);
        const Push p{(float)iw, (float)ih, (float)W, (float)H, nit};
        for (int rep = 0; rep < 6; rep++) { // a primeira esquenta; mede a melhor das outras
            VkCommandBuffer c = comeca();
            vkCmdResetQueryPool(c, qp, 0, 2); vkCmdWriteTimestamp(c, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, qp, 0);
            for (int i = 0; i < 2; i++) {
                vkCmdBindPipeline(c, VK_PIPELINE_BIND_POINT_COMPUTE, P.p[i]);
                vkCmdBindDescriptorSets(c, VK_PIPELINE_BIND_POINT_COMPUTE, P.l[i], 0, 1, &set[i], 0, nullptr);
                vkCmdPushConstants(c, P.l[i], VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof p, &p);
                vkCmdDispatch(c, (W + 7) / 8, (H + 7) / 8, 1);
                VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER}; mb.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT; mb.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_TRANSFER_READ_BIT;
                vkCmdPipelineBarrier(c, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &mb, 0, nullptr, 0, nullptr);
            }
            vkCmdWriteTimestamp(c, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, qp, 1);
            if (rep == 5) {
                VkBufferImageCopy r{}; r.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}; r.imageExtent = {W, H, 1};
                vkCmdCopyImageToBuffer(c, b.img, VK_IMAGE_LAYOUT_GENERAL, down.b, 1, &r);
            }
            termina(c);
            uint64_t ts[2]; VK(vkGetQueryPoolResults(dev, qp, 0, 2, sizeof ts, ts, 8, VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT));
            const double t = (ts[1] - ts[0]) * pp.limits.timestampPeriod / 1e6;
            if (rep && (ms[v] == 0 || t < ms[v])) ms[v] = t;
        }
        res[v].assign((uint8_t *)down.map, (uint8_t *)down.map + (size_t)W * H * 4);
    }
    // diferença
    size_t dif = 0, dif2 = 0; int maxd = 0; double soma = 0;
    for (size_t i = 0; i < (size_t)W * H; i++)
        for (int c = 0; c < 3; c++) {
            int d = std::abs((int)res[0][i * 4 + c] - (int)res[1][i * 4 + c]); soma += d;
            if (d) dif++; if (d > 1) dif2++; if (d > maxd) maxd = d;
        }
    std::printf("%ux%u -> %ux%u nitidez %.2f: antigo %.3f ms, novo %.3f ms | canais diferentes %zu (%.4f%%), >1: %zu, máx %d, média %.5f\n", iw, ih, W, H, nit, ms[0], ms[1],
                dif, 100.0 * dif / (W * H * 3.0), dif2, maxd, soma / (W * H * 3.0));
    if (argc > 9) for (int v = 0; v < 2; v++) {
        std::string nome = std::string(argv[9]) + (v ? "_novo.ppm" : "_antigo.ppm"); FILE *f = std::fopen(nome.c_str(), "wb"); std::fprintf(f, "P6\n%u %u\n255\n", W, H);
        for (size_t i = 0; i < (size_t)W * H; i++) std::fwrite(&res[v][i * 4], 1, 3, f); std::fclose(f);
    }
    return 0;
}
