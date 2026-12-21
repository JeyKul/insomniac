// Synthetic GPU subtests (Vulkan), included by vk_engine.cpp inside namespace
// insgpu. Test definitions, sizes and the timing loop are in gpu_shared.hpp
// and shared with the OpenGL backend (gl_engine.cpp).

class Synthetic {
public:
    explicit Synthetic(Device& d) : dev_(d) {
        // image() and keep() hand out references: never reallocate.
        images_.reserve(16);
        buffers_.reserve(16);
    }
    virtual ~Synthetic() {
        vkDeviceWaitIdle(dev_.dev);
        for (auto f : framebuffers_) vkDestroyFramebuffer(dev_.dev, f, nullptr);
        for (auto p : pipelines_) vkDestroyPipeline(dev_.dev, p, nullptr);
        for (auto l : layouts_) vkDestroyPipelineLayout(dev_.dev, l, nullptr);
        for (auto l : setLayouts_) vkDestroyDescriptorSetLayout(dev_.dev, l, nullptr);
        if (pool_) vkDestroyDescriptorPool(dev_.dev, pool_, nullptr);
        for (auto s : samplers_) vkDestroySampler(dev_.dev, s, nullptr);
        for (auto r : renderPasses_) vkDestroyRenderPass(dev_.dev, r, nullptr);
        for (auto m : modules_) vkDestroyShaderModule(dev_.dev, m, nullptr);
        for (auto& i : images_) dev_.destroy(i);
        for (auto& b : buffers_) dev_.destroy(b);
    }
    // Record `iterations` units of work; `first` numbers them across batches.
    virtual void record(VkCommandBuffer cmd, uint32_t iterations, uint64_t first) = 0;
    double work = 0.0;    // units (triangles, texels, ...) per iteration
    std::string detail;   // JSON object with the test's fixed parameters

protected:
    Device& dev_;
    std::vector<VkFramebuffer> framebuffers_;
    std::vector<VkPipeline> pipelines_;
    std::vector<VkPipelineLayout> layouts_;
    std::vector<VkDescriptorSetLayout> setLayouts_;
    std::vector<VkSampler> samplers_;
    std::vector<VkRenderPass> renderPasses_;
    std::vector<VkShaderModule> modules_;
    std::vector<Image> images_;
    std::vector<Buffer> buffers_;
    VkDescriptorPool pool_ = VK_NULL_HANDLE;

    VkShaderModule shader(const uint32_t* code, size_t bytes) {
        modules_.push_back(dev_.shader(code, bytes));
        return modules_.back();
    }
    Image& image(uint32_t w, uint32_t h, VkFormat f, VkImageUsageFlags usage, VkImageAspectFlags aspect, uint32_t mips = 1) {
        images_.push_back(dev_.image(w, h, f, usage, aspect, mips));
        return images_.back();
    }
    Buffer& keep(Buffer b) {
        buffers_.push_back(b);
        return buffers_.back();
    }
    VkRenderPass render_pass(VkFormat color, VkImageLayout colorFinal, VkFormat depth) {
        renderPasses_.push_back(make_render_pass(dev_.dev, color, colorFinal, depth,
                                                 VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL, false));
        return renderPasses_.back();
    }
    VkFramebuffer framebuffer(VkRenderPass rp, std::initializer_list<VkImageView> views, uint32_t w, uint32_t h) {
        std::vector<VkImageView> v(views);
        VkFramebufferCreateInfo ci{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
        ci.renderPass = rp;
        ci.attachmentCount = static_cast<uint32_t>(v.size());
        ci.pAttachments = v.data();
        ci.width = w;
        ci.height = h;
        ci.layers = 1;
        VkFramebuffer fb;
        check(vkCreateFramebuffer(dev_.dev, &ci, nullptr, &fb), "vkCreateFramebuffer");
        framebuffers_.push_back(fb);
        return fb;
    }
    VkDescriptorSetLayout set_layout(VkDescriptorType type, uint32_t count, VkShaderStageFlags stages) {
        std::vector<VkDescriptorSetLayoutBinding> b(count);
        for (uint32_t i = 0; i < count; ++i) b[i] = {i, type, 1, stages, nullptr};
        VkDescriptorSetLayoutCreateInfo ci{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
        ci.bindingCount = count;
        ci.pBindings = b.data();
        VkDescriptorSetLayout l;
        check(vkCreateDescriptorSetLayout(dev_.dev, &ci, nullptr, &l), "vkCreateDescriptorSetLayout");
        setLayouts_.push_back(l);
        return l;
    }
    VkPipelineLayout pipeline_layout(VkDescriptorSetLayout set, VkShaderStageFlags pushStages, uint32_t pushBytes) {
        VkPushConstantRange range{pushStages, 0, pushBytes};
        VkPipelineLayoutCreateInfo ci{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        ci.setLayoutCount = set ? 1 : 0;
        ci.pSetLayouts = &set;
        ci.pushConstantRangeCount = 1;
        ci.pPushConstantRanges = &range;
        VkPipelineLayout l;
        check(vkCreatePipelineLayout(dev_.dev, &ci, nullptr, &l), "vkCreatePipelineLayout");
        layouts_.push_back(l);
        return l;
    }
    VkDescriptorSet allocate(VkDescriptorSetLayout layout) {
        if (!pool_) {
            const VkDescriptorPoolSize sizes[2] = {{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 16},
                                                   {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 16}};
            VkDescriptorPoolCreateInfo pi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
            pi.maxSets = 8;
            pi.poolSizeCount = 2;
            pi.pPoolSizes = sizes;
            check(vkCreateDescriptorPool(dev_.dev, &pi, nullptr, &pool_), "vkCreateDescriptorPool");
        }
        VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        ai.descriptorPool = pool_;
        ai.descriptorSetCount = 1;
        ai.pSetLayouts = &layout;
        VkDescriptorSet s;
        check(vkAllocateDescriptorSets(dev_.dev, &ai, &s), "vkAllocateDescriptorSets");
        return s;
    }
    void write_image(VkDescriptorSet set, uint32_t binding, VkSampler sampler, VkImageView view) {
        VkDescriptorImageInfo info{sampler, view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
        VkWriteDescriptorSet w{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        w.dstSet = set;
        w.dstBinding = binding;
        w.descriptorCount = 1;
        w.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        w.pImageInfo = &info;
        vkUpdateDescriptorSets(dev_.dev, 1, &w, 0, nullptr);
    }
    void write_buffer(VkDescriptorSet set, uint32_t binding, const Buffer& b) {
        VkDescriptorBufferInfo info{b.buffer, 0, VK_WHOLE_SIZE};
        VkWriteDescriptorSet w{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        w.dstSet = set;
        w.dstBinding = binding;
        w.descriptorCount = 1;
        w.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        w.pBufferInfo = &info;
        vkUpdateDescriptorSets(dev_.dev, 1, &w, 0, nullptr);
    }
    VkSampler sampler(bool mips, VkSamplerAddressMode address) {
        VkSamplerCreateInfo si{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
        si.magFilter = si.minFilter = VK_FILTER_LINEAR;
        si.mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR;
        si.addressModeU = si.addressModeV = si.addressModeW = address;
        si.maxLod = mips ? VK_LOD_CLAMP_NONE : 0.f;
        VkSampler s;
        check(vkCreateSampler(dev_.dev, &si, nullptr, &s), "vkCreateSampler");
        samplers_.push_back(s);
        return s;
    }
    VkPipeline graphics(const PipelineDesc& d) {
        pipelines_.push_back(make_pipeline(dev_.dev, d));
        return pipelines_.back();
    }
    VkPipeline compute(VkShaderModule module, VkPipelineLayout layout) {
        VkComputePipelineCreateInfo ci{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
        ci.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        ci.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
        ci.stage.module = module;
        ci.stage.pName = "main";
        ci.layout = layout;
        VkPipeline p;
        check(vkCreateComputePipelines(dev_.dev, VK_NULL_HANDLE, 1, &ci, nullptr, &p), "vkCreateComputePipelines");
        pipelines_.push_back(p);
        return p;
    }
    void begin(VkCommandBuffer cmd, VkRenderPass rp, VkFramebuffer fb, uint32_t w, uint32_t h, bool depth) {
        VkClearValue clears[2] = {};
        clears[1].depthStencil = {1.f, 0};
        VkRenderPassBeginInfo bi{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
        bi.renderPass = rp;
        bi.framebuffer = fb;
        bi.renderArea.extent = {w, h};
        bi.clearValueCount = depth ? 2 : 1;
        bi.pClearValues = clears;
        vkCmdBeginRenderPass(cmd, &bi, VK_SUBPASS_CONTENTS_INLINE);
        set_viewport(cmd, w, h);
    }
    VkFormat depth_format() const {
        for (VkFormat f : {VK_FORMAT_D32_SFLOAT, VK_FORMAT_X8_D24_UNORM_PACK32, VK_FORMAT_D16_UNORM})
            if (dev_.supports(f, VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT)) return f;
        throw VkError("no usable depth format");
    }
};

// ---- Geometry: instanced meshes, vertex throughput (triangles/s)
class GeometryTest : public Synthetic {
public:
    explicit GeometryTest(Device& d) : Synthetic(d) {
        std::vector<float> verts;
        std::vector<uint32_t> idx;
        build_test_icosphere(verts, idx);
        indexCount_ = static_cast<uint32_t>(idx.size());
        vb_ = keep(dev_.upload(verts.data(), verts.size() * sizeof(float), VK_BUFFER_USAGE_VERTEX_BUFFER_BIT)).buffer;
        ib_ = keep(dev_.upload(idx.data(), idx.size() * sizeof(uint32_t), VK_BUFFER_USAGE_INDEX_BUFFER_BIT)).buffer;

        const VkFormat depth = depth_format();
        Image& color = image(kTestWidth, kTestHeight, VK_FORMAT_R8G8B8A8_UNORM, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT,
                             VK_IMAGE_ASPECT_COLOR_BIT);
        Image& z = image(kTestWidth, kTestHeight, depth, VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT, VK_IMAGE_ASPECT_DEPTH_BIT);
        rp_ = render_pass(VK_FORMAT_R8G8B8A8_UNORM, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, depth);
        fb_ = framebuffer(rp_, {color.view, z.view}, kTestWidth, kTestHeight);
        layout_ = pipeline_layout(VK_NULL_HANDLE, VK_SHADER_STAGE_VERTEX_BIT, 8);
        PipelineDesc pd;
        pd.vs = shader(spv_t_geometry_vert, sizeof(spv_t_geometry_vert));
        pd.fs = shader(spv_t_geometry_frag, sizeof(spv_t_geometry_frag));
        pd.bindings = {{0, 24, VK_VERTEX_INPUT_RATE_VERTEX}};
        pd.attributes = {{0, 0, VK_FORMAT_R32G32B32_SFLOAT, 0}, {1, 0, VK_FORMAT_R32G32B32_SFLOAT, 12}};
        pd.renderPass = rp_;
        pd.layout = layout_;
        pipeline_ = graphics(pd);
        work = static_cast<double>(indexCount_ / 3) * kGeometryInstances;
        detail = geometry_detail(indexCount_ / 3);
    }
    void record(VkCommandBuffer cmd, uint32_t iterations, uint64_t first) override {
        // One render pass per iteration, like one frame: tiling GPUs bin each
        // separately instead of accumulating an unbounded primitive list.
        for (uint32_t i = 0; i < iterations; ++i) {
            begin(cmd, rp_, fb_, kTestWidth, kTestHeight, true);
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline_);
            const VkDeviceSize zero = 0;
            vkCmdBindVertexBuffers(cmd, 0, 1, &vb_, &zero);
            vkCmdBindIndexBuffer(cmd, ib_, 0, VK_INDEX_TYPE_UINT32);
            const float push[2] = {static_cast<float>(kTestWidth) / kTestHeight, geometry_time(first + i)};
            vkCmdPushConstants(cmd, layout_, VK_SHADER_STAGE_VERTEX_BIT, 0, sizeof(push), push);
            vkCmdDrawIndexed(cmd, indexCount_, kGeometryInstances, 0, 0, 0);
            vkCmdEndRenderPass(cmd);
        }
    }

private:
    VkBuffer vb_, ib_;
    uint32_t indexCount_ = 0;
    VkRenderPass rp_;
    VkFramebuffer fb_;
    VkPipelineLayout layout_;
    VkPipeline pipeline_;
};

// ---- Texture & fill: multi-texture sampling, blending, overdraw (texels/s)
class TextureTest : public Synthetic {
public:
    explicit TextureTest(Device& d) : Synthetic(d) {
        // The scene's four CC0 colour maps (sRGB, full mip chains).
        const std::vector<PackedTexture> pack = load_texture_pack();
        const char* const* names = kTextureTestMaps;
        size_t total = 0;
        std::vector<const PackedTexture*> picks;
        for (int k = 0; k < 4; ++k) {
            const char* n = names[k];
            const PackedTexture* t = nullptr;
            for (const auto& c : pack)
                if (c.name == n) t = &c;
            if (!t || t->channels != 3) throw VkError(std::string("texture pack is missing ") + n);
            picks.push_back(t);
            for (const auto& l : t->levels) total += (l.size() + 15) & ~size_t(15);
        }
        Buffer staging = dev_.buffer(total, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, true);
        size_t offset = 0;
        std::vector<std::vector<VkBufferImageCopy>> copies(4);
        Image* tex[4];
        for (int s = 0; s < 4; ++s) {
            const PackedTexture* t = picks[static_cast<size_t>(s)];
            tex[s] = &image(t->width, t->height, VK_FORMAT_R8G8B8A8_SRGB,
                            VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, VK_IMAGE_ASPECT_COLOR_BIT, t->mips);
            for (uint32_t m = 0; m < t->mips; ++m) {
                std::memcpy(static_cast<uint8_t*>(staging.mapped) + offset, t->levels[m].data(), t->levels[m].size());
                VkBufferImageCopy c{};
                c.bufferOffset = offset;
                c.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, m, 0, 1};
                c.imageExtent = {std::max(1u, t->width >> m), std::max(1u, t->height >> m), 1};
                copies[static_cast<size_t>(s)].push_back(c);
                offset += (t->levels[m].size() + 15) & ~size_t(15);
            }
        }
        dev_.submit_now([&](VkCommandBuffer cmd) {
            for (int s = 0; s < 4; ++s) {
                const uint32_t mips = static_cast<uint32_t>(copies[static_cast<size_t>(s)].size());
                VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
                b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
                b.image = tex[s]->image;
                b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, mips, 0, 1};
                b.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
                b.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
                b.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
                vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &b);
                vkCmdCopyBufferToImage(cmd, staging.buffer, tex[s]->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, mips,
                                       copies[static_cast<size_t>(s)].data());
                b.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
                b.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
                b.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
                b.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
                vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 0, nullptr, 0, nullptr, 1, &b);
            }
        });
        dev_.destroy(staging);

        Image& color = image(kTestWidth, kTestHeight, VK_FORMAT_R8G8B8A8_UNORM, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT,
                             VK_IMAGE_ASPECT_COLOR_BIT);
        rp_ = render_pass(VK_FORMAT_R8G8B8A8_UNORM, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_FORMAT_UNDEFINED);
        fb_ = framebuffer(rp_, {color.view}, kTestWidth, kTestHeight);
        VkDescriptorSetLayout sl = set_layout(VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 4, VK_SHADER_STAGE_FRAGMENT_BIT);
        layout_ = pipeline_layout(sl, VK_SHADER_STAGE_FRAGMENT_BIT, 8);
        set_ = allocate(sl);
        // Trilinear, no anisotropy (optional in Vulkan; GPUs would differ in work).
        const VkSampler smp = sampler(true, VK_SAMPLER_ADDRESS_MODE_REPEAT);
        for (uint32_t i = 0; i < 4; ++i) write_image(set_, i, smp, tex[i]->view);
        PipelineDesc pd;
        pd.vs = shader(spv_fullscreen_vert, sizeof(spv_fullscreen_vert));
        pd.fs = shader(spv_t_texfill_frag, sizeof(spv_t_texfill_frag));
        pd.depthTest = pd.depthWrite = false;
        pd.additive = true;
        pd.renderPass = rp_;
        pd.layout = layout_;
        pipeline_ = graphics(pd);
        work = 4.0 * kTestWidth * kTestHeight;  // four filtered samples per pixel per layer
        detail = texture_detail();
    }
    void record(VkCommandBuffer cmd, uint32_t iterations, uint64_t first) override {
        // One iteration = one blended full-screen layer; 16 layers per pass.
        for (uint32_t i = 0; i < iterations;) {
            begin(cmd, rp_, fb_, kTestWidth, kTestHeight, false);
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline_);
            vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout_, 0, 1, &set_, 0, nullptr);
            for (uint32_t layer = 0; layer < kTextureLayersPerPass && i < iterations; ++layer, ++i) {
                float push[2];
                texture_offset(first + i, push);
                vkCmdPushConstants(cmd, layout_, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(push), push);
                vkCmdDraw(cmd, 3, 1, 0, 0);
            }
            vkCmdEndRenderPass(cmd);
        }
    }

private:
    VkRenderPass rp_;
    VkFramebuffer fb_;
    VkPipelineLayout layout_;
    VkDescriptorSet set_;
    VkPipeline pipeline_;
};

// ---- Shader math: full-screen procedural raymarch, fp32 (pixels/s)
class ShaderMathTest : public Synthetic {
public:
    explicit ShaderMathTest(Device& d) : Synthetic(d) {
        Image& color = image(kTestWidth, kTestHeight, VK_FORMAT_R8G8B8A8_UNORM, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT,
                             VK_IMAGE_ASPECT_COLOR_BIT);
        rp_ = render_pass(VK_FORMAT_R8G8B8A8_UNORM, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_FORMAT_UNDEFINED);
        fb_ = framebuffer(rp_, {color.view}, kTestWidth, kTestHeight);
        layout_ = pipeline_layout(VK_NULL_HANDLE, VK_SHADER_STAGE_FRAGMENT_BIT, 12);
        PipelineDesc pd;
        pd.vs = shader(spv_fullscreen_vert, sizeof(spv_fullscreen_vert));
        pd.fs = shader(spv_t_raymarch_frag, sizeof(spv_t_raymarch_frag));
        pd.depthTest = pd.depthWrite = false;
        pd.renderPass = rp_;
        pd.layout = layout_;
        pipeline_ = graphics(pd);
        work = static_cast<double>(kTestWidth) * kTestHeight;
        detail = shader_detail();
    }
    void record(VkCommandBuffer cmd, uint32_t iterations, uint64_t first) override {
        for (uint32_t i = 0; i < iterations; ++i) {
            begin(cmd, rp_, fb_, kTestWidth, kTestHeight, false);
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline_);
            const float push[3] = {static_cast<float>(kTestWidth), static_cast<float>(kTestHeight),
                                   raymarch_time(first + i)};
            vkCmdPushConstants(cmd, layout_, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(push), push);
            vkCmdDraw(cmd, 3, 1, 0, 0);
            vkCmdEndRenderPass(cmd);
        }
    }

private:
    VkRenderPass rp_;
    VkFramebuffer fb_;
    VkPipelineLayout layout_;
    VkPipeline pipeline_;
};

// ---- Compute: N-body + parallel reduction (interactions/s)
class ComputeTest : public Synthetic {
public:
    explicit ComputeTest(Device& d) : Synthetic(d) {
        std::vector<float> pos, vel;
        build_test_bodies(pos, vel);
        const VkBufferUsageFlags storage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
        const Buffer& a = keep(dev_.upload(pos.data(), pos.size() * sizeof(float), storage));
        const Buffer& b = keep(dev_.upload(pos.data(), pos.size() * sizeof(float), storage));
        const Buffer& v = keep(dev_.upload(vel.data(), vel.size() * sizeof(float), storage));
        const Buffer& e = keep(dev_.buffer((kBodies / 256) * sizeof(float), storage, false));
        VkDescriptorSetLayout sl = set_layout(VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 4, VK_SHADER_STAGE_COMPUTE_BIT);
        layout_ = pipeline_layout(sl, VK_SHADER_STAGE_COMPUTE_BIT, 8);
        for (int s = 0; s < 2; ++s) {
            sets_[s] = allocate(sl);
            write_buffer(sets_[s], 0, s == 0 ? a : b);
            write_buffer(sets_[s], 1, s == 0 ? b : a);
            write_buffer(sets_[s], 2, v);
            write_buffer(sets_[s], 3, e);
        }
        nbody_ = compute(shader(spv_t_nbody_comp, sizeof(spv_t_nbody_comp)), layout_);
        reduce_ = compute(shader(spv_t_reduce_comp, sizeof(spv_t_reduce_comp)), layout_);
        work = static_cast<double>(kBodies) * kBodies;
        detail = compute_detail();
    }
    void record(VkCommandBuffer cmd, uint32_t iterations, uint64_t first) override {
        struct { uint32_t count; float dt; } push{kBodies, 0.01f};
        const VkAccessFlags rw = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
        const VkPipelineStageFlags cs = VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;
        // The previous batch's dispatches may still be writing.
        memory_barrier(cmd, rw, rw, cs, cs);
        for (uint32_t i = 0; i < iterations; ++i) {
            const VkDescriptorSet set = sets_[(first + i) & 1];
            vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, layout_, 0, 1, &set, 0, nullptr);
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, nbody_);
            vkCmdPushConstants(cmd, layout_, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(push), &push);
            vkCmdDispatch(cmd, kBodies / 256, 1, 1);
            memory_barrier(cmd, rw, rw, cs, cs);
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, reduce_);
            vkCmdDispatch(cmd, kBodies / 256, 1, 1);
            memory_barrier(cmd, rw, rw, cs, cs);
        }
    }

private:
    VkPipelineLayout layout_;
    VkDescriptorSet sets_[2];
    VkPipeline nbody_, reduce_;
};

// ---- Bandwidth: multi-pass blur on large render targets (bytes/s effective)
class BandwidthTest : public Synthetic {
public:
    explicit BandwidthTest(Device& d) : Synthetic(d) {
        const VkFormat f = VK_FORMAT_R16G16B16A16_SFLOAT;
        const VkImageUsageFlags usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
        Image& a = image(kBlurWidth, kBlurHeight, f, usage, VK_IMAGE_ASPECT_COLOR_BIT);
        Image& b = image(kBlurWidth, kBlurHeight, f, usage, VK_IMAGE_ASPECT_COLOR_BIT);
        rp_ = render_pass(f, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_FORMAT_UNDEFINED);
        fbA_ = framebuffer(rp_, {a.view}, kBlurWidth, kBlurHeight);
        fbB_ = framebuffer(rp_, {b.view}, kBlurWidth, kBlurHeight);
        VkDescriptorSetLayout sl = set_layout(VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT);
        layout_ = pipeline_layout(sl, VK_SHADER_STAGE_FRAGMENT_BIT, 8);
        const VkSampler smp = sampler(false, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE);
        readA_ = allocate(sl);
        readB_ = allocate(sl);
        write_image(readA_, 0, smp, a.view);
        write_image(readB_, 0, smp, b.view);
        PipelineDesc pd;
        pd.vs = shader(spv_fullscreen_vert, sizeof(spv_fullscreen_vert));
        pd.fs = shader(spv_t_blur_frag, sizeof(spv_t_blur_frag));
        pd.depthTest = pd.depthWrite = false;
        pd.renderPass = rp_;
        pd.layout = layout_;
        pipeline_ = graphics(pd);
        // Clear both targets once so the first pass samples defined data in
        // SHADER_READ_ONLY layout.
        dev_.submit_now([&](VkCommandBuffer cmd) {
            for (VkFramebuffer fb : {fbA_, fbB_}) {
                begin(cmd, rp_, fb, kBlurWidth, kBlurHeight, false);
                vkCmdEndRenderPass(cmd);
            }
        });
        // Effective traffic: each pass reads and writes every 8-byte texel once.
        work = 2.0 * kBlurWidth * kBlurHeight * 16.0;
        detail = bandwidth_detail();
    }
    void record(VkCommandBuffer cmd, uint32_t iterations, uint64_t) override {
        for (uint32_t i = 0; i < iterations; ++i) {
            for (int pass = 0; pass < 2; ++pass) {
                begin(cmd, rp_, pass == 0 ? fbB_ : fbA_, kBlurWidth, kBlurHeight, false);
                vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline_);
                const VkDescriptorSet set = pass == 0 ? readA_ : readB_;
                vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout_, 0, 1, &set, 0, nullptr);
                const float step[2] = {pass == 0 ? 1.f / kBlurWidth : 0.f, pass == 0 ? 0.f : 1.f / kBlurHeight};
                vkCmdPushConstants(cmd, layout_, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(step), step);
                vkCmdDraw(cmd, 3, 1, 0, 0);
                vkCmdEndRenderPass(cmd);
            }
        }
    }

private:
    VkRenderPass rp_;
    VkFramebuffer fbA_, fbB_;
    VkPipelineLayout layout_;
    VkDescriptorSet readA_, readB_;
    VkPipeline pipeline_;
};

std::unique_ptr<Synthetic> make_synthetic(int test, Device& d) {
    switch (test) {
    case kTestGeometry: return std::unique_ptr<Synthetic>(new GeometryTest(d));
    case kTestTexture: return std::unique_ptr<Synthetic>(new TextureTest(d));
    case kTestShaderMath: return std::unique_ptr<Synthetic>(new ShaderMathTest(d));
    case kTestCompute: return std::unique_ptr<Synthetic>(new ComputeTest(d));
    case kTestBandwidth: return std::unique_ptr<Synthetic>(new BandwidthTest(d));
    default: throw VkError("unknown GPU test");
    }
}

std::string run_synthetic(int test, int deviceIndex, int warmupMs, int durationMs) {
    g_progress = 0;
    g_cancel = false;
    warmupMs = std::max(0, std::min(10000, warmupMs));
    durationMs = std::max(500, std::min(60000, durationMs));
    Instance instance(nullptr);
    const auto devices = instance.devices();
    if (devices.empty()) throw VkError("no Vulkan 1.1 GPU found");
    if (deviceIndex < 0) deviceIndex = default_device(devices);
    if (deviceIndex >= static_cast<int>(devices.size())) throw VkError("invalid device index");

    std::string result;
    {
        Device device(devices[static_cast<size_t>(deviceIndex)], VK_NULL_HANDLE);
        std::unique_ptr<Synthetic> t = make_synthetic(test, device);

        VkCommandBuffer cmds[2];
        VkCommandBufferAllocateInfo ai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
        ai.commandPool = device.pool;
        ai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        ai.commandBufferCount = 2;
        check(vkAllocateCommandBuffers(device.dev, &ai, cmds), "vkAllocateCommandBuffers");
        VkFence fences[2];
        VkFenceCreateInfo fi{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
        fi.flags = VK_FENCE_CREATE_SIGNALED_BIT;
        for (auto& f : fences) check(vkCreateFence(device.dev, &fi, nullptr, &f), "vkCreateFence");

        int slot = 0;
        auto submit = [&](uint32_t n, uint64_t first) {
            check(vkWaitForFences(device.dev, 1, &fences[slot], VK_TRUE, UINT64_MAX), "vkWaitForFences");
            vkResetFences(device.dev, 1, &fences[slot]);
            vkResetCommandBuffer(cmds[slot], 0);
            VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
            bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
            vkBeginCommandBuffer(cmds[slot], &bi);
            t->record(cmds[slot], n, first);
            vkEndCommandBuffer(cmds[slot]);
            VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
            si.commandBufferCount = 1;
            si.pCommandBuffers = &cmds[slot];
            check(vkQueueSubmit(device.queue, 1, &si, fences[slot]), "vkQueueSubmit");
            slot ^= 1;
        };
        auto wait_all = [&]() { check(vkWaitForFences(device.dev, 2, fences, VK_TRUE, UINT64_MAX), "vkWaitForFences"); };
        const SyntheticTiming timing = time_synthetic(warmupMs, durationMs, submit, wait_all);
        const uint64_t iterations = timing.iterations;
        const double seconds = timing.seconds;
        const uint32_t batch = timing.batch;
        for (auto f : fences) vkDestroyFence(device.dev, f, nullptr);
        vkFreeCommandBuffers(device.dev, device.pool, 2, cmds);

        const bool cancelled = g_cancel.load();
        const double throughput = seconds > 0.0 ? static_cast<double>(iterations) * t->work / seconds : 0.0;
        std::ostringstream o;
        o.setf(std::ios::fixed);
        o.precision(3);
        o << "{\"ok\":" << ((!cancelled && iterations > 0) ? "true" : "false")
          << ",\"test\":\"" << kGpuTests[test].id << "\",\"name\":\"" << kGpuTests[test].name << "\""
          << ",\"unit\":\"" << kGpuTests[test].unit << "\",\"api\":\"vulkan\""
          << ",\"scoreVersion\":\"" << INS_GPU_SCORE_VERSION << "\""
          << ",\"throughput\":" << throughput << ",\"iterations\":" << iterations << ",\"seconds\":" << seconds
          << ",\"workPerIteration\":" << t->work << ",\"batch\":" << batch
          << ",\"warmupMs\":" << warmupMs << ",\"durationMs\":" << durationMs
          << ",\"params\":" << t->detail
          << ",\"validation\":" << (instance.validation ? "true" : "false")
          << ",\"device\":" << device_json(devices[static_cast<size_t>(deviceIndex)], deviceIndex)
          << ",\"error\":\"" << (cancelled ? "cancelled" : "") << "\"}";
        result = o.str();
    }
    return result;
}
