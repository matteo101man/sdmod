#include "game.hh"
#include "log.hh"
#include <atomic>
#include <memory>
#include <map>
#include <string>
#include <cmath>
#include <cstdint>
#include <fstream>
#include <cstring>
#include <initializer_list>
#include <vector>

namespace sdmod
{
    uint32_t Hash32(const char* value);
    void* IncheonHavokBody(void* object);

    namespace {
        template<typename T>
        struct HavokArray {
            T* data;
            int size;
            uint32_t capacityAndFlags;
        };

        struct alignas(16) Vertex { float x, y, z, unused; };
        struct Triangle { uint32_t a, b, c, material; };
        struct Geometry {
            uintptr_t vtable;
            uint32_t reference;
            uint32_t padding;
            HavokArray<Vertex> vertices;
            HavokArray<Triangle> triangles;
        };
        static_assert(sizeof(Geometry) == 0x30);

        struct Face {
            int startEdge, startUserEdge;
            int16_t edgeCount, userEdgeCount, cluster;
            uint16_t padding;
        };
        struct Edge {
            int a, b;
            uint32_t oppositeEdge, oppositeFace;
            uint8_t flags, padding;
            uint16_t userEdgeCost;
        };
        struct alignas(16) Mesh {
            uintptr_t vtable;
            uint32_t reference;
            uint32_t padding;
            HavokArray<Face> faces;
            HavokArray<Edge> edges;
            HavokArray<Vertex> vertices;
            HavokArray<void> streamingSets, faceData, edgeData;
            int faceDataStride, edgeDataStride;
            uint8_t flags;
            Vertex bounds[2];
            float erosionRadius;
            uint64_t userData;
        };
        static_assert(sizeof(Mesh) == 0xB0 && offsetof(Mesh, bounds) == 0x80);

        struct alignas(16) GenerationSettings {
            float characterHeight;
            Vertex up;
            float quantization, maximumSlope;
            uint8_t winding;
            uint8_t reserved[0x100 - 0x29];
            HavokArray<uint64_t> materialMap;
            uint8_t weldSettings[8];
            float minimumCharacterWidth;
            uint8_t widthUsage;
            uint8_t nativeTail[0x1F0 - 0x11D];
        };
        static_assert(sizeof(GenerationSettings) == 0x1F0 &&
            offsetof(GenerationSettings, minimumCharacterWidth) == 0x118);

        struct TreeStorage {
            HavokArray<uint8_t> nodes;
            Vertex bounds[2];
        };
        struct StaticTree {
            uintptr_t vtable;
            uint32_t reference, padding;
            uint64_t reserved;
            TreeStorage* storage;
        };
        struct StaticMediator {
            uintptr_t vtable;
            uint32_t reference, padding;
            StaticTree* tree;
            Mesh* mesh;
        };

        using Bytes = std::vector<uint8_t>;
        struct LocalFixup { uint32_t source, target; };
        struct GlobalFixup { uint32_t source, section, target; };
        struct PackClass { uint32_t signature; const char* name; };

        template<typename T>
        void Append(Bytes& bytes, const T* data, size_t count)
        {
            if (!count) return;
            const auto* start = reinterpret_cast<const uint8_t*>(data);
            bytes.insert(bytes.end(), start, start + sizeof(T) * count);
        }

        void Pad(Bytes& bytes, uint8_t value = 0) { bytes.resize((bytes.size() + 15) & ~size_t(15), value); }

        template<typename T>
        void PackArray(Bytes& bytes, std::vector<LocalFixup>& fixups, uint32_t slot, const T* items, int count, size_t stride = sizeof(T))
        {
            const uint32_t size = static_cast<uint32_t>(count);
            const uint32_t capacity = size | 0x80000000u;
            memcpy(bytes.data() + slot + 8, &size, 4);
            memcpy(bytes.data() + slot + 12, &capacity, 4);
            if (!count) return;
            Pad(bytes);
            fixups.push_back({slot, static_cast<uint32_t>(bytes.size())});
            Append(bytes, reinterpret_cast<const uint8_t*>(items), count * stride);
        }

        void Section(Bytes& file, const char* name, uint32_t start, const uint32_t* ends)
        {
            char tag[20]{};
            strcpy_s(tag, name);
            tag[19] = static_cast<char>(0xFF);
            constexpr uint32_t reserved[] = {UINT32_MAX, UINT32_MAX, UINT32_MAX, UINT32_MAX};
            Append(file, tag, sizeof(tag));
            Append(file, &start, 1);
            Append(file, ends, 6);
            Append(file, reserved, 4);
        }

        Bytes PackHavok(Bytes data, const std::vector<LocalFixup>& local,
            std::initializer_list<GlobalFixup> global, std::initializer_list<PackClass> classes)
        {
            Bytes nameTable;
            std::vector<uint32_t> classNames;
            const auto name = [&](const PackClass& descriptor) {
                Append(nameTable, &descriptor.signature, 1);
                nameTable.push_back(9);
                const auto position = static_cast<uint32_t>(nameTable.size());
                Append(nameTable, descriptor.name, strlen(descriptor.name) + 1);
                return position;
            };
            name({0x33D42383, "hkClass"});
            name({0xB0EFA719, "hkClassMember"});
            name({0x8A3609CF, "hkClassEnum"});
            name({0xCE6F8A6C, "hkClassEnumItem"});
            for (const auto& descriptor : classes) classNames.push_back(name(descriptor));
            Pad(nameTable, 0xFF);

            Pad(data);
            const uint32_t localsAt = static_cast<uint32_t>(data.size());
            Append(data, local.data(), local.size());
            Pad(data, 0xFF);
            const uint32_t globalsAt = static_cast<uint32_t>(data.size());
            Append(data, global.begin(), global.size());
            Pad(data, 0xFF);
            const uint32_t virtualsAt = static_cast<uint32_t>(data.size());
            for (size_t index = 0; index < classNames.size(); ++index) {
                const GlobalFixup finish{index == 0 ? 0u : 0x20u, 0u, classNames[index]};
                Append(data, &finish, 1);
            }
            Pad(data, 0xFF);
            const uint32_t end = static_cast<uint32_t>(data.size());

            Bytes file;
            const uint32_t prefix[] = {0x57E0E057, 0x10C0C010, 0, 11, 0x01000108, 3, 2, 0, 0, classNames.front()};
            constexpr char version[16] = "hk_2013.2.0-r1";
            constexpr uint32_t trailer[] = {0, UINT32_MAX};
            Append(file, prefix, sizeof(prefix) / sizeof(*prefix));
            Append(file, version, sizeof(version));
            file.back() = 0xFF;
            Append(file, trailer, 2);

            const auto namesSize = static_cast<uint32_t>(nameTable.size());
            const uint32_t namesEnds[] = {namesSize, namesSize, namesSize, namesSize, namesSize, namesSize};
            const uint32_t emptyEnds[6]{};
            const uint32_t dataEnds[] = {localsAt, globalsAt, virtualsAt, end, end, end};
            const uint32_t dataAt = 0x100 + namesSize;
            Section(file, "__classnames__", 0x100, namesEnds);
            Section(file, "__types__", dataAt, emptyEnds);
            Section(file, "__data__", dataAt, dataEnds);
            Append(file, nameTable.data(), nameTable.size());
            Append(file, data.data(), data.size());
            return file;
        }

        bool WriteNavPacks(const Mesh& mesh, const TreeStorage& tree)
        {
            if (mesh.streamingSets.size) return false;
            Bytes meshData(sizeof(Mesh));
            memcpy(meshData.data() + 0x70, &mesh.faceDataStride, sizeof(Mesh) - 0x70);
            std::vector<LocalFixup> meshFixups;
            PackArray(meshData, meshFixups, 0x10, mesh.faces.data, mesh.faces.size);
            PackArray(meshData, meshFixups, 0x20, mesh.edges.data, mesh.edges.size);
            PackArray(meshData, meshFixups, 0x30, mesh.vertices.data, mesh.vertices.size);
            PackArray(meshData, meshFixups, 0x40, static_cast<const uint8_t*>(nullptr), 0);
            PackArray(meshData, meshFixups, 0x50, static_cast<const uint8_t*>(mesh.faceData.data), mesh.faceData.size, 4);
            PackArray(meshData, meshFixups, 0x60, static_cast<const uint8_t*>(mesh.edgeData.data), mesh.edgeData.size, 4);

            Bytes treeData(0x50);
            memcpy(treeData.data() + 0x30, tree.bounds, sizeof(tree.bounds));
            std::vector<LocalFixup> treeFixups;
            PackArray(treeData, treeFixups, 0x20, tree.nodes.data, tree.nodes.size, 6);

            Bytes linksData(0x20);
            std::vector<LocalFixup> linksFixups;
            PackArray(linksData, linksFixups, 0x10, static_cast<const uint8_t*>(nullptr), 0);

            const auto baked = PackHavok(std::move(meshData), meshFixups, {}, {{0xB05DF99F, "hkaiNavMesh"}});
            const auto mediator = PackHavok(std::move(treeData), treeFixups, {{0x18, 2, 0x20}},
                {{0x534BBF11, "hkcdStaticAabbTree"}, {0x33735476, "hkcdStaticTreeDefaultTreeStorage6"}});
            const auto links = PackHavok(std::move(linksData), linksFixups, {}, {{0x4D57E44A, "hkaiUserEdgePairArray"}});
            const uint32_t header[] = {0x4B484349, static_cast<uint32_t>(baked.size()),
                static_cast<uint32_t>(mediator.size()), static_cast<uint32_t>(links.size())};
            std::ofstream file("sdmod\\incheon-nav.hknav", std::ios::binary);
            file.write(reinterpret_cast<const char*>(header), sizeof(header));
            for (const auto* part : {&baked, &mediator, &links})
                file.write(reinterpret_cast<const char*>(part->data()), part->size());
            return !!file;
        }

        void BakeQueryTree(Mesh& mesh)
        {
            static constexpr Func mediatorCtor{"hkaiStaticTreeNavMeshQueryMediator constructor", 0, 0xBD5620,
                "48 8D 05 71 7B E8 00 C7 41 08 FF FF 01 00"};
            static constexpr Func mediatorDtor{"hkaiStaticTreeNavMeshQueryMediator destructor", 0, 0xBD5670,
                "40 53 48 83 EC 20 48 8D 05 1B 7B E8 00"};
            static constexpr Func setMesh{"hkaiStaticTreeNavMeshQueryMediator::setNavMesh", 0, 0xBD56D0,
                "48 8B C4 48 89 70 20 57 48 81 EC 80 00 00 00"};
            const auto make = reinterpret_cast<void(__fastcall*)(StaticMediator*)>(Resolve(mediatorCtor));
            const auto destroy = reinterpret_cast<void(__fastcall*)(StaticMediator*)>(Resolve(mediatorDtor));
            const auto set = reinterpret_cast<void(__fastcall*)(StaticMediator*, Mesh*)>(Resolve(setMesh));
            if (!make || !destroy || !set) {
                Log("incheon: native Havok query tree functions unavailable");
                return;
            }
            StaticMediator mediator{};
            make(&mediator);
            set(&mediator, &mesh);
            if (mediator.tree && mediator.tree->storage && mediator.tree->storage->nodes.size > 0) {
                const auto& tree = *mediator.tree->storage;
                const bool written = WriteNavPacks(mesh, tree);
                Log("incheon: native Havok query tree has %d nodes, pack %s",
                    tree.nodes.size, written ? "written" : "failed");
            }
            destroy(&mediator);
        }

        struct GeometryHeader { uint32_t magic, vertices, triangles; };
        constexpr uint32_t geometryMagic = 0x56414E49; // INAV
        constexpr uint32_t externalArray = 0x80000000;
        constexpr char inputPath[] = "sdmod\\incheon-nav-input.bin";

        template<typename T>
        bool ReadArray(std::ifstream& file, uint32_t count, std::vector<T>& output)
        {
            output.resize(count);
            return !!file.read(reinterpret_cast<char*>(output.data()), sizeof(T) * count);
        }

        bool ReadGeometry(const char* path, std::vector<Vertex>& vertices, std::vector<Triangle>& triangles)
        {
            std::ifstream input(path, std::ios::binary);
            GeometryHeader header{};
            if (!input.read(reinterpret_cast<char*>(&header), sizeof(header)) || header.magic != geometryMagic ||
                header.vertices < 3 || header.vertices > 250000 || !header.triangles || header.triangles > 500000 ||
                !ReadArray(input, header.vertices, vertices) || !ReadArray(input, header.triangles, triangles)) return false;
            for (const auto& vertex : vertices)
                if (!std::isfinite(vertex.x) || !std::isfinite(vertex.y) || !std::isfinite(vertex.z)) return false;
            for (const auto& tri : triangles)
                if (tri.a >= header.vertices || tri.b >= header.vertices || tri.c >= header.vertices) return false;
            return true;
        }

        void BakeIncheonNav()
        {
            std::vector<Vertex> vertices;
            std::vector<Triangle> triangles;
            if (!ReadGeometry(inputPath, vertices, triangles)) {
                Log("incheon: invalid Havok bake geometry");
                return;
            }

            static constexpr Func settingsCtor{"hkaiNavMeshGenerationSettings::hkaiNavMeshGenerationSettings", 0, 0xB48320,
                "48 89 5C 24 08 57 48 83 EC 20 C7 01 00 00 E0 3F"};
            static constexpr Func meshCtor{"hkaiNavMesh::hkaiNavMesh", 0, 0xBE3300,
                "C7 41 08 FF FF 01 00 33 D2 48 8D 05"};
            static constexpr Func meshDtor{"hkaiNavMesh::~hkaiNavMesh", 0, 0xBE33E0,
                "48 89 5C 24 18 55 48 83 EC 20 33 ED"};
            static constexpr Func generator{"hkaiNavMeshGenerationUtils::generateNavMesh", 0, 0xB6E4C0,
                "48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18"};
            using Generate = int(__fastcall*)(const GenerationSettings*, Geometry*, Mesh*, void*);
            const auto setup = reinterpret_cast<void(__fastcall*)(GenerationSettings*)>(Resolve(settingsCtor));
            const auto construct = reinterpret_cast<void(__fastcall*)(Mesh*)>(Resolve(meshCtor));
            const auto destroy = reinterpret_cast<void(__fastcall*)(Mesh*)>(Resolve(meshDtor));
            const auto generate = reinterpret_cast<Generate>(Resolve(generator));
            if (!setup || !construct || !destroy || !generate) {
                Log("incheon: native Havok bake functions unavailable");
                return;
            }

            GenerationSettings settings{};
            setup(&settings);
            settings.up = {0.f, 0.f, 1.f, 0.f};
            settings.maximumSlope = .7853982f;
            settings.minimumCharacterWidth = .70f;
            settings.widthUsage = 2; // Erode the navmesh boundary by half the character width.
            // Ground retains the game's Generic material flag. Material 2 only cuts obstacles.
            uint64_t cuttingMaterial = 2 | (uint64_t{2} << 32);
            settings.materialMap = {&cuttingMaterial, 1, externalArray | 1};
            Geometry geometry{Base() + 0x16884A8, 0x1FFFF, 0,
                {vertices.data(), static_cast<int>(vertices.size()), static_cast<uint32_t>(vertices.size()) | externalArray},
                {triangles.data(), static_cast<int>(triangles.size()), static_cast<uint32_t>(triangles.size()) | externalArray}};
            Mesh mesh{};
            construct(&mesh);
            Log("incheon: baking %zu terrain triangles with the game's Havok generator", triangles.size());
            const int result = generate(&settings, &geometry, &mesh, nullptr);
            Log("incheon: Havok bake result=%d faces=%d edges=%d vertices=%d",
                result, mesh.faces.size, mesh.edges.size, mesh.vertices.size);
            if (mesh.faces.size > 0 && mesh.edges.size > 0 && mesh.vertices.size > 0) {
                BakeQueryTree(mesh);
                std::ofstream output("sdmod\\incheon-nav-bake.obj");
                for (int i = 0; i < mesh.vertices.size; ++i) {
                    const auto& vertex = mesh.vertices.data[i];
                    output << "v " << vertex.x << ' ' << vertex.y << ' ' << vertex.z << '\n';
                }
                for (int i = 0; i < mesh.faces.size; ++i) {
                    const auto& face = mesh.faces.data[i];
                    output << "f";
                    for (int edge = 0; edge < face.edgeCount; ++edge)
                        output << ' ' << mesh.edges.data[face.startEdge + edge].a + 1;
                    output << '\n';
                }
                if (output) Log("incheon: wrote native baked polygons to sdmod\\incheon-nav-bake.obj");
            }
            destroy(&mesh);
        }
    }

    namespace {
        constexpr uint32_t navMagic = 0x4B484349;
        constexpr char sectionName[] = "SDMOD_IncheonNav";
        constexpr char bakedPath[] = "sdmod\\\\mods\\\\incheon_maps\\\\incheon-nav.hknav";
        using LoadNativeNav = void(__fastcall*)(void*, uint32_t, const char*, void*, uint32_t,
            void*, uint32_t, void*, uint32_t);
        using UnloadNativeNav = void(__fastcall*)(void*, uint32_t);
        static Bytes gNativeNav;
        static bool gLoadAttempted;
        static bool gNativeNavLoaded;
        static std::atomic<uint32_t> gIslandMeshUid;

        bool SupportsIncheonHavok()
        {
            static const bool supported = DetectBuild() == Build::GogCL492282;
            return supported;
        }

        void* NavManager()
        {
            return *reinterpret_cast<void**>(Base() + 0x23AD7B8);
        }

        bool ValidPack(const uint8_t* part, uint32_t length)
        {
            constexpr uint8_t magic[] = {0x57, 0xE0, 0xE0, 0x57, 0x10, 0xC0, 0xC0, 0x10};
            if (length < 0x100 || (length & 15) || memcmp(part, magic, sizeof(magic))) return false;
            for (uint32_t offset = 0x40; offset < 0x100; offset += 0x40) {
                uint32_t start, end;
                memcpy(&start, part + offset + 20, sizeof(start));
                memcpy(&end, part + offset + 44, sizeof(end));
                if (start < 0x100 || start > length || end > length - start) return false;
            }
            return true;
        }

        void LoadIncheonNav()
        {
            if (gLoadAttempted) return;
            auto* manager = NavManager();
            if (!manager) return;
            gLoadAttempted = true;
            std::ifstream file(bakedPath, std::ios::binary);
            if (!file) return;
            static constexpr Func loader{"HavokNavManager::LoadNavMesh", 0, 0xEF730,
                "48 8B C4 4C 89 48 20 89 50 10 48 89 48 08"};
            const auto load = reinterpret_cast<LoadNativeNav>(Resolve(loader));
            if (!load) return;
            uint32_t header[4]{};
            if (!file.read(reinterpret_cast<char*>(header), sizeof(header)) || header[0] != navMagic) return;
            const uint64_t total = uint64_t(header[1]) + header[2] + header[3];
            if (total > 32 * 1024 * 1024) return;
            gNativeNav.resize(static_cast<size_t>(total));
            if (!file.read(reinterpret_cast<char*>(gNativeNav.data()), gNativeNav.size())) {
                gNativeNav.clear();
                return;
            }
            auto* mesh = gNativeNav.data();
            auto* tree = mesh + header[1];
            auto* links = tree + header[2];
            if (!ValidPack(mesh, header[1]) || !ValidPack(tree, header[2]) || !ValidPack(links, header[3])) {
                gNativeNav.clear();
                Log("incheon: baked Havok package is invalid");
                return;
            }

            const auto& cells = *reinterpret_cast<const uint32_t*>(static_cast<uint8_t*>(manager) + 0x28);
            const auto oldCount = cells;
            load(manager, Hash32(sectionName), sectionName, mesh, header[1], tree, header[2], links, header[3]);
            gNativeNavLoaded = cells == oldCount + 1;
            Log("incheon: native Havok island navigation %s (sections %u -> %u)",
                gNativeNavLoaded ? "loaded" : "unavailable", oldCount, cells);
            if (!gNativeNavLoaded) return;

            struct alignas(16) NavPosition {
                uintptr_t vtable;
                float point[3];
                uint32_t padding;
                bool valid;
                Vertex meshPosition;
                uint32_t key, uid;
            };
            static_assert(offsetof(NavPosition, key) == 0x30);
            using Validate = void(__fastcall*)(NavPosition*, float, float, float);
            const auto vtable = Base() + 0x1693068;
            const auto validate = *reinterpret_cast<const Validate*>(vtable);
            const char* names[] = {"quay", "railhead", "port town", "west depot", "observation hill", "open sea"};
            const Vertex samples[] = {
                {-954.f, -865.f, 4.20f, 0.f}, {-1065.f, -804.f, 4.20f, 0.f},
                {-1072.f, -1082.f, 4.20f, 0.f}, {-1465.f, -1085.f, 4.20f, 0.f},
                {-768.f, -1255.f, 15.50f, 0.f}, {-1750.f, -1500.f, 0.f, 0.f}
            };
            for (size_t index = 0; index < std::size(samples); ++index) {
                const auto& sample = samples[index];
                NavPosition target{};
                target.vtable = vtable;
                target.point[0] = sample.x;
                target.point[1] = sample.y;
                target.point[2] = sample.z;
                target.key = target.uid = UINT32_MAX;
                validate(&target, .85f, 1.25f, .35f);
                if (index == 0 && target.key != UINT32_MAX) gIslandMeshUid = target.uid;
                Log("incheon: native Havok %s sample on island mesh=%d (uid %08X key %08X)",
                    names[index], target.key != UINT32_MAX && target.uid == gIslandMeshUid,
                    target.uid, target.key);
            }
        }
    }

    namespace {
        struct alignas(16) CollisionSubpart {
            uint16_t typeFlags{}, shapeInfo{}, materialStride{}, materialIndexStride{};
            const void* materialIndices{};
            const void* materials{};
            uint64_t userData{};
            int triangleCount{};
            const Vertex* vertices{};
            int vertexCount{};
            const Triangle* indices{};
            uint16_t vertexStride{sizeof(Vertex)};
            int triangleOffset{-1};
            uint16_t indexStride{sizeof(Triangle)};
            uint8_t indexType{3}, flipWinding{};
            Vertex extrusion{};
            Vertex translation{};
            Vertex rotation{0.f, 0.f, 0.f, 1.f};
            Vertex scale{1.f, 1.f, 1.f, 0.f};
        };
        static_assert(sizeof(CollisionSubpart) == 0x90 &&
            offsetof(CollisionSubpart, indices) == 0x38 &&
            offsetof(CollisionSubpart, extrusion) == 0x50);

        struct alignas(16) MoppSettings {
            Vertex axisAlignedFit{.05f, .05f, .05f, 0.f};
            float relativeNodeFit{.05f}, absoluteNodeFit{.05f}, triangleFit{.025f};
            uint8_t shapeKeys{1}, splitting{}, chunking{}, interleaved{}, cacheExtents{};
        };
        static_assert(sizeof(MoppSettings) == 0x30);

        constexpr char reliefPath[] = "sdmod\\mods\\wolmi_dem\\wolmi-relief.bin";

        void* BuildIncheonCollisionMesh(const char* path)
        {
            static constexpr Func meshCtor{"hkpExtendedMeshShape", 0, 0xD11F10,
                "48 89 5C 24 08 57 48 83 EC 30 BA 0D 00 00 00 41"};
            static constexpr Func addPart{"hkpExtendedMeshShape::addTrianglesSubpart", 0, 0xD126F0,
                "48 89 5C 24 08 57 48 83 EC 60 0F 29 74 24 50 48"};
            static constexpr Func compiler{"hkpMoppUtility::buildCode", 0, 0xD08AD0,
                "48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 70"};
            static constexpr Func moppCtor{"hkpMoppBvTreeShape", 0, 0xD0C3F0,
                "48 89 5C 24 08 57 48 83 EC 20 48 8B DA BA 09 00"};
            static constexpr Func dropRef{"hkReferencedObject::removeReference", 0, 0xC55270,
                "40 53 48 83 EC 20 66 83 79 08 00 48 8B D9"};
            const auto createMesh = reinterpret_cast<void(__fastcall*)(void*, float, int)>(Resolve(meshCtor));
            const auto add = reinterpret_cast<void(__fastcall*)(void*, const CollisionSubpart*)>(Resolve(addPart));
            const auto cook = reinterpret_cast<void*(__fastcall*)(void*, const MoppSettings*, void*)>(Resolve(compiler));
            const auto createTree = reinterpret_cast<void(__fastcall*)(void*, void*, void*)>(Resolve(moppCtor));
            const auto release = reinterpret_cast<void(__fastcall*)(void*)>(Resolve(dropRef));
            if (!createMesh || !add || !cook || !createTree || !release) return nullptr;

            const auto tlsSlot = *reinterpret_cast<const DWORD*>(Base() + 0x24A6430);
            auto* router = static_cast<uint8_t*>(TlsGetValue(tlsSlot));
            auto* heap = router ? *reinterpret_cast<void**>(router + 0x58) : nullptr;
            if (!heap) return nullptr;
            const auto allocate = reinterpret_cast<void*(__fastcall*)(void*, int)>((*reinterpret_cast<void***>(heap))[1]);
            // Havok retains pointers into these arrays for the lifetime of the shared collision shape.
            auto vertices = std::make_unique<std::vector<Vertex>>();
            auto triangles = std::make_unique<std::vector<Triangle>>();
            if (!ReadGeometry(path, *vertices, *triangles)) return nullptr;

            // Enforce upward-facing CCW winding on floor tiles so Havok never
            // produces inverted contacts that pull characters or wheels through terrain.
            if (std::strstr(path, "wolmi-floor-") || std::strstr(path, "wolmi-relief")) {
                for (auto& tri : *triangles) {
                    const auto& va = (*vertices)[tri.a];
                    const auto& vb = (*vertices)[tri.b];
                    const auto& vc = (*vertices)[tri.c];
                    const float crossZ = (vb.x - va.x) * (vc.y - va.y) - (vb.y - va.y) * (vc.x - va.x);
                    if (crossZ < 0.f) std::swap(tri.b, tri.c);
                }
            }

            auto* mesh = static_cast<uint8_t*>(allocate(heap, 0x140));
            if (!mesh) return nullptr;
            createMesh(mesh, .02f, 8);
            CollisionSubpart part{};
            part.triangleCount = static_cast<int>(triangles->size());
            part.indices = triangles->data();
            part.vertexCount = static_cast<int>(vertices->size());
            part.vertices = vertices->data();
            add(mesh, &part);
            const MoppSettings settings{};
            auto* code = cook(mesh + 0x20, &settings, nullptr);
            auto* shape = code ? allocate(heap, 0x70) : nullptr;
            if (shape) createTree(shape, mesh, code);
            if (code) release(code);
            release(mesh);
            Log("incheon: mesh collision %s (%zu triangles) %s", shape ? "cooked" : "unavailable", triangles->size(), path);
            if (shape) {
                vertices.release();
                triangles.release();
            }
            return shape;
        }
    }

    bool ApplyIncheonCollisionMesh(void* object, const char* path)
    {
        auto* body = static_cast<uint8_t*>(IncheonHavokBody(object));
        if (!body) return false;
        static constexpr Func replaceShape{"hkpRigidBody::setShape", 0, 0xD62870,
            "48 89 5C 24 18 57 48 83 EC 40 48 8B 41 10 48 8B"};
        static const auto replace = reinterpret_cast<int(__fastcall*)(void*, void*)>(Resolve(replaceShape));
        if (!replace) return false;
        static std::map<std::string, void*> shapes;
        auto result = shapes.try_emplace(path, nullptr);
        if (result.second) {
            result.first->second = BuildIncheonCollisionMesh(path);
            if (!result.first->second) Log("incheon: could not load mesh collision %s", path);
        }
        auto* shape = result.first->second;
        if (!shape) return false;
        auto*& current = *reinterpret_cast<void**>(body + 0x20);
        if (current != shape) replace(body, shape);
        return current == shape;
    }

    bool ApplyIncheonRelief(void* object, const float* position, bool floorTile)
    {
        if (!floorTile) return ApplyIncheonCollisionMesh(object, reliefPath);
        char path[MAX_PATH];
        sprintf_s(path, "sdmod\\mods\\wolmi_dem\\wolmi-floor-%d-%d.bin", int(position[0]), int(position[1]));
        return ApplyIncheonCollisionMesh(object, path);
    }

    bool IncheonReliefAvailable()
    {
        return SupportsIncheonHavok() && GetFileAttributesA(reliefPath) != INVALID_FILE_ATTRIBUTES;
    }

    void ResetIncheonNav()
    {
        if (gNativeNavLoaded) {
            static constexpr Func unloader{"HavokNavManager::UnloadNavMesh", 0, 0xF2150,
                "40 55 57 41 55 41 56 48 83 EC 28 45 33 ED"};
            static const auto unload = reinterpret_cast<UnloadNativeNav>(Resolve(unloader));
            if (auto* manager = NavManager(); manager) {
                if (!unload) return;
                unload(manager, Hash32(sectionName));
            }
            gNativeNavLoaded = false;
        }
        gNativeNav.clear();
        gLoadAttempted = false;
        gIslandMeshUid = 0;
    }

    uint32_t IncheonBakedNavUid() { return gIslandMeshUid.load(); }

    void IncheonNavBakeFrame()
    {
        if (!SupportsIncheonHavok()) return;
        static const bool bake = GetPrivateProfileIntA("incheon", "nav_bake", 0, ".\\\\sdmod\\\\sdmod.ini") != 0;
        if (bake) {
            static bool attempted;
            if (!attempted) {
                attempted = true;
                BakeIncheonNav();
            }
        } else LoadIncheonNav();
    }
}
