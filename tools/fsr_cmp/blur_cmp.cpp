// Confere o desfoque do pós (post_blur.comp) novo contra o antigo, bit a bit, em dados aleatórios.
//   blur_cmp <antigo.spv> <novo.spv>
// O antigo despacha grupos 8x8; o novo, faixas de 64 na direção do desfoque (como o gxm_vk.cpp).
#include <vulkan/vulkan.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cmath>
#include <vector>
#include <random>

#define VK(x) do { VkResult r_ = (x); if (r_ != VK_SUCCESS) { std::fprintf(stderr, "%s = %d (linha %d)\n", #x, (int)r_, __LINE__); std::exit(1); } } while (0)
static VkDevice dev; static VkPhysicalDevice phys; static VkQueue q; static VkCommandPool pool;

static std::vector<uint8_t> le(const char *p) {
    FILE *f = std::fopen(p, "rb"); if (!f) { std::fprintf(stderr, "não abre %s\n", p); std::exit(1); }
    std::fseek(f, 0, SEEK_END); long n = std::ftell(f); std::fseek(f, 0, SEEK_SET);
    std::vector<uint8_t> v((size_t)n); std::fread(v.data(), 1, (size_t)n, f); std::fclose(f); return v;
}
static uint32_t mem_tipo(uint32_t bits, VkMemoryPropertyFlags fl) {
    VkPhysicalDeviceMemoryProperties mp; vkGetPhysicalDeviceMemoryProperties(phys, &mp);
    for (uint32_t i = 0; i < mp.memoryTypeCount; i++) if ((bits >> i & 1) && (mp.memoryTypes[i].propertyFlags & fl) == fl) return i;
    std::exit(3);
}
struct Img { VkImage img; VkDeviceMemory mem; VkImageView view; uint32_t w, h, bpp; VkFormat fmt; };
static Img imagem(uint32_t w, uint32_t h, VkFormat fmt, uint32_t bpp) {
    Img m{}; m.w = w, m.h = h, m.bpp = bpp, m.fmt = fmt;
    VkImageCreateInfo ci{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO}; ci.imageType = VK_IMAGE_TYPE_2D; ci.format = fmt; ci.extent = {w, h, 1};
    ci.mipLevels = 1; ci.arrayLayers = 1; ci.samples = VK_SAMPLE_COUNT_1_BIT; ci.tiling = VK_IMAGE_TILING_OPTIMAL;
    ci.usage = VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    VK(vkCreateImage(dev, &ci, nullptr, &m.img)); VkMemoryRequirements r; vkGetImageMemoryRequirements(dev, m.img, &r);
    VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO}; ai.allocationSize = r.size; ai.memoryTypeIndex = mem_tipo(r.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    VK(vkAllocateMemory(dev, &ai, nullptr, &m.mem)); VK(vkBindImageMemory(dev, m.img, m.mem, 0));
    VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO}; vi.image = m.img; vi.viewType = VK_IMAGE_VIEW_TYPE_2D; vi.format = fmt;
    vi.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}; VK(vkCreateImageView(dev, &vi, nullptr, &m.view)); return m;
}
struct Buf { VkBuffer b; VkDeviceMemory mem; void *map; };
static Buf buffer(VkDeviceSize n) {
    Buf b{}; VkBufferCreateInfo ci{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO}; ci.size = n; ci.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    VK(vkCreateBuffer(dev, &ci, nullptr, &b.b)); VkMemoryRequirements r; vkGetBufferMemoryRequirements(dev, b.b, &r);
    VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO}; ai.allocationSize = r.size;
    ai.memoryTypeIndex = mem_tipo(r.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    VK(vkAllocateMemory(dev, &ai, nullptr, &b.mem)); VK(vkBindBufferMemory(dev, b.b, b.mem, 0)); VK(vkMapMemory(dev, b.mem, 0, n, 0, &b.map)); return b;
}
static VkCommandBuffer comeca() {
    VkCommandBufferAllocateInfo ai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO}; ai.commandPool = pool; ai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY; ai.commandBufferCount = 1;
    VkCommandBuffer c; VK(vkAllocateCommandBuffers(dev, &ai, &c)); VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO}; VK(vkBeginCommandBuffer(c, &bi)); return c;
}
static void termina(VkCommandBuffer c) {
    VK(vkEndCommandBuffer(c)); VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO}; si.commandBufferCount = 1; si.pCommandBuffers = &c;
    VK(vkQueueSubmit(q, 1, &si, VK_NULL_HANDLE)); VK(vkQueueWaitIdle(q)); vkFreeCommandBuffers(dev, pool, 1, &c);
}
static void tudo(VkCommandBuffer c) {
    VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER}; mb.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT; mb.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
    vkCmdPipelineBarrier(c, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 1, &mb, 0, nullptr, 0, nullptr);
}
static void envia(Img &m, const void *dados, Buf &tmp) {
    std::memcpy(tmp.map, dados, (size_t)m.w * m.h * m.bpp);
    VkCommandBuffer c = comeca(); VkBufferImageCopy r{}; r.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}; r.imageExtent = {m.w, m.h, 1};
    vkCmdCopyBufferToImage(c, tmp.b, m.img, VK_IMAGE_LAYOUT_GENERAL, 1, &r); termina(c);
}
static std::vector<uint8_t> recebe(Img &m, Buf &tmp) {
    VkCommandBuffer c = comeca(); VkBufferImageCopy r{}; r.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}; r.imageExtent = {m.w, m.h, 1};
    vkCmdCopyImageToBuffer(c, m.img, VK_IMAGE_LAYOUT_GENERAL, tmp.b, 1, &r); termina(c);
    return std::vector<uint8_t>((uint8_t *)tmp.map, (uint8_t *)tmp.map + (size_t)m.w * m.h * m.bpp);
}
static uint16_t f2h(float f) { // fp32 -> fp16 (normais, sem arredondamento especial: só dado de teste)
    uint32_t x; std::memcpy(&x, &f, 4); uint32_t s = (x >> 16) & 0x8000, e = ((x >> 23) & 255), m = x & 0x7FFFFF;
    if (e < 113) return (uint16_t)s; return (uint16_t)(s | ((e - 112) << 10) | (m >> 13));
}
struct Push { float s2v[16]; float p[12][4]; };

int main(int argc, char **argv) {
    if (argc < 3) return 2;
    VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO}; app.apiVersion = VK_API_VERSION_1_1;
    VkInstanceCreateInfo ic{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO}; ic.pApplicationInfo = &app;
    const char *val = "VK_LAYER_KHRONOS_validation"; if (getenv("VALIDA")) ic.enabledLayerCount = 1, ic.ppEnabledLayerNames = &val;
    VkInstance inst; VK(vkCreateInstance(&ic, nullptr, &inst)); uint32_t n = 1; vkEnumeratePhysicalDevices(inst, &n, &phys);
    float pr = 1; VkDeviceQueueCreateInfo qi{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO}; qi.queueFamilyIndex = 0; qi.queueCount = 1; qi.pQueuePriorities = &pr;
    VkDeviceCreateInfo dc{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO}; dc.queueCreateInfoCount = 1; dc.pQueueCreateInfos = &qi; VK(vkCreateDevice(phys, &dc, nullptr, &dev));
    vkGetDeviceQueue(dev, 0, 0, &q); VkCommandPoolCreateInfo pc{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO}; VK(vkCreateCommandPool(dev, &pc, nullptr, &pool));
    VkSamplerCreateInfo si{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO}; si.magFilter = si.minFilter = VK_FILTER_LINEAR;
    si.addressModeU = si.addressModeV = si.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE; VkSampler smp; VK(vkCreateSampler(dev, &si, nullptr, &smp));
    // o mesmo layout do pós (post_common.glsl)
    const VkDescriptorType T[11] = {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,
                                    VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,
                                    VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
                                    VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE};
    VkDescriptorSetLayoutBinding b[11]{};
    for (int i = 0; i < 11; i++) b[i].binding = i, b[i].descriptorType = T[i], b[i].descriptorCount = 1, b[i].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
    VkDescriptorSetLayoutCreateInfo dl{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO}; dl.bindingCount = 11; dl.pBindings = b; VkDescriptorSetLayout dsl; VK(vkCreateDescriptorSetLayout(dev, &dl, nullptr, &dsl));
    VkPushConstantRange prg{VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(Push)};
    VkPipelineLayoutCreateInfo pl{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO}; pl.setLayoutCount = 1; pl.pSetLayouts = &dsl; pl.pushConstantRangeCount = 1; pl.pPushConstantRanges = &prg;
    VkPipelineLayout lay; VK(vkCreatePipelineLayout(dev, &pl, nullptr, &lay));
    VkPipeline pipe[2];
    for (int v = 0; v < 2; v++) {
        std::vector<uint8_t> code = le(argv[1 + v]); VkShaderModuleCreateInfo mi{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO}; mi.codeSize = code.size(); mi.pCode = (const uint32_t *)code.data();
        VkShaderModule m; VK(vkCreateShaderModule(dev, &mi, nullptr, &m));
        VkComputePipelineCreateInfo ci{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO}; ci.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO};
        ci.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT; ci.stage.module = m; ci.stage.pName = "main"; ci.layout = lay; VK(vkCreateComputePipelines(dev, VK_NULL_HANDLE, 1, &ci, nullptr, &pipe[v]));
    }
    VkDescriptorPoolSize ps[2] = {{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 5}, {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 6}};
    VkDescriptorPoolCreateInfo dp{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO}; dp.flags = VK_DESCRIPTOR_POOL_CREATE_FREE_DESCRIPTOR_SET_BIT; dp.maxSets = 1; dp.poolSizeCount = 2; dp.pPoolSizes = ps; VkDescriptorPool dpool; VK(vkCreateDescriptorPool(dev, &dp, nullptr, &dpool));
    VkQueryPoolCreateInfo qpc{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO}; qpc.queryType = VK_QUERY_TYPE_TIMESTAMP; qpc.queryCount = 2; VkQueryPool qp; VK(vkCreateQueryPool(dev, &qpc, nullptr, &qp));
    VkPhysicalDeviceProperties pp; vkGetPhysicalDeviceProperties(phys, &pp);

    struct Caso { uint32_t hw, hh; float br, dr; bool A, C, ao; } casos[] = {
        {480, 272, 1.5f, 1.25f, false, true, false},  // 1x, só DOF (o que o jogo usa)
        {960, 544, 3.0f, 2.5f, false, true, false},   // 2x
        {1440, 816, 4.5f, 3.75f, false, true, false}, // 3x
        {1920, 1088, 6.0f, 5.0f, false, true, false}, // 4x
        {481, 273, 1.5f, 1.25f, true, true, true},    // tamanho ímpar, bloom + oclusão + DOF
        {1441, 817, 4.5f, 3.75f, true, true, true},
        {700, 400, 7.0f, 8.0f, true, true, true},     // passo acima da faixa: lê direto
        {300, 1000, 2.0f, 6.0f, true, false, true},   // só bloom/oclusão, imagem alta
    };
    bool tudo_igual = true;
    for (const Caso &k : casos) {
        const uint32_t W = k.hw * 2, H = k.hh * 2;
        Img color = imagem(W, H, VK_FORMAT_R8G8B8A8_UNORM, 4), depth = imagem(W, H, VK_FORMAT_R32_SFLOAT, 4), out = imagem(W, H, VK_FORMAT_R8G8B8A8_UNORM, 4);
        Img A = imagem(k.hw, k.hh, VK_FORMAT_R16G16B16A16_SFLOAT, 8), B = imagem(k.hw, k.hh, VK_FORMAT_R16G16B16A16_SFLOAT, 8);
        Img C = imagem(k.hw, k.hh, VK_FORMAT_R16G16B16A16_SFLOAT, 8), D = imagem(k.hw, k.hh, VK_FORMAT_R16G16B16A16_SFLOAT, 8), F = imagem(1, 1, VK_FORMAT_R16G16B16A16_SFLOAT, 8);
        Img *todas[] = {&color, &depth, &out, &A, &B, &C, &D, &F};
        { VkCommandBuffer c = comeca(); for (Img *m : todas) { VkImageMemoryBarrier ib{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER}; ib.dstAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
              ib.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED; ib.newLayout = VK_IMAGE_LAYOUT_GENERAL; ib.srcQueueFamilyIndex = ib.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED; ib.image = m->img;
              ib.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}; vkCmdPipelineBarrier(c, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr, 0, nullptr, 1, &ib); }
          termina(c); }
        VkDescriptorSet set; VkDescriptorSetAllocateInfo da{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO}; da.descriptorPool = dpool; da.descriptorSetCount = 1; da.pSetLayouts = &dsl; VK(vkAllocateDescriptorSets(dev, &da, &set));
        Img *liga[11] = {&color, &depth, &A, &B, &A, &out, &C, &D, &C, &D, &F};
        VkDescriptorImageInfo ii[11]; VkWriteDescriptorSet wr[11]{};
        for (int i = 0; i < 11; i++) { ii[i] = {T[i] == VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER ? smp : VK_NULL_HANDLE, liga[i]->view, VK_IMAGE_LAYOUT_GENERAL};
            wr[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET; wr[i].dstSet = set; wr[i].dstBinding = i; wr[i].descriptorCount = 1; wr[i].descriptorType = T[i]; wr[i].pImageInfo = &ii[i]; }
        vkUpdateDescriptorSets(dev, 11, wr, 0, nullptr);
        Buf tmp = buffer((VkDeviceSize)W * H * 8);
        std::mt19937 rng(1234);
        std::uniform_real_distribution<float> u(0.f, 1.f);
        std::vector<uint16_t> hA((size_t)k.hw * k.hh * 4), hC(hA.size());
        for (auto &x : hA) x = f2h(u(rng) * 2.f); for (auto &x : hC) x = f2h(u(rng));
        std::vector<float> hz((size_t)W * H); for (auto &z : hz) z = u(rng) < 0.1f ? 1.0f : 0.9f + 0.1f * u(rng);
        Push p{}; p.p[3][0] = (float)k.hw, p.p[3][1] = (float)k.hh, p.p[3][3] = k.br, p.p[4][3] = k.dr, p.p[0][2] = k.ao ? 1.6f : 0.f;
        p.p[11][1] = k.A ? 1.f : 0.f, p.p[11][2] = k.C ? 1.f : 0.f, p.p[2][1] = (float)W, p.p[2][2] = (float)H;
        std::vector<uint8_t> res[2][2];
        double ms[2] = {};
        for (int v = 0; v < 2; v++) {
            envia(A, hA.data(), tmp), envia(C, hC.data(), tmp), envia(depth, hz.data(), tmp);
            VkCommandBuffer c = comeca();
            vkCmdResetQueryPool(c, qp, 0, 2); vkCmdWriteTimestamp(c, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, qp, 0);
            vkCmdBindPipeline(c, VK_PIPELINE_BIND_POINT_COMPUTE, pipe[v]); vkCmdBindDescriptorSets(c, VK_PIPELINE_BIND_POINT_COMPUTE, lay, 0, 1, &set, 0, nullptr);
            for (int vert = 0; vert < 2; vert++) {
                p.p[2][3] = (float)vert; vkCmdPushConstants(c, lay, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof p, &p);
                if (v == 0) vkCmdDispatch(c, (k.hw + 7) / 8, (k.hh + 7) / 8, 1);
                else vkCmdDispatch(c, vert ? k.hw : (k.hw + 63) / 64, vert ? (k.hh + 63) / 64 : k.hh, 1);
                tudo(c);
            }
            vkCmdWriteTimestamp(c, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, qp, 1);
            termina(c);
            uint64_t ts[2]; VK(vkGetQueryPoolResults(dev, qp, 0, 2, sizeof ts, ts, 8, VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT));
            ms[v] = (ts[1] - ts[0]) * pp.limits.timestampPeriod / 1e6;
            res[v][0] = recebe(A, tmp), res[v][1] = recebe(C, tmp);
        }
        size_t difA = 0, difC = 0;
        for (size_t i = 0; i < res[0][0].size(); i++) difA += res[0][0][i] != res[1][0][i], difC += res[0][1][i] != res[1][1][i];
        tudo_igual &= difA == 0 && difC == 0;
        std::printf("%4ux%-4u passo bloom %.2f dof %.2f %s%s%s: bytes diferentes uA %zu, uC %zu | antigo %.3f ms, novo %.3f ms\n", k.hw, k.hh, k.br, k.dr,
                    k.A ? "bloom " : "", k.C ? "dof " : "", k.ao ? "oclusão" : "", difA, difC, ms[0], ms[1]);
        vkFreeDescriptorSets(dev, dpool, 1, &set);
    }
    std::printf(tudo_igual ? "IGUAL BIT A BIT EM TODOS OS CASOS\n" : "HÁ DIFERENÇA\n");
    return tudo_igual ? 0 : 1;
}
