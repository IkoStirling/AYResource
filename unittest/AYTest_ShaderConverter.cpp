#include "AYResource/Converter/ShaderConverter.h"
#include "AYResource/assetsImpl/Shader.h"
#include "AYStorage/Guid.h"
#include "AYTest.h"

#include <filesystem>
#include <fstream>

using namespace ayt::resource;

TEST_SUITE(ShaderConverterTests)

TEST_CASE(UpdatesDiskAndReturnsNoArtifactOnFailedWrite) {
    namespace fs = std::filesystem;
    const std::string dir = ayt::test::testTmpPath("shader_converter_reimport");
    fs::create_directories(dir);
    const std::string source = dir + "/shader.glsl";
    const std::string firstSource = "#version 150\nvoid main() { gl_Position = vec4(1.0); }\n";
    const std::string secondSource = "#version 150\nvoid main() { gl_Position = vec4(0.125); }\n";
    std::ofstream(source) << firstSource;
    ShaderConverter converter(source);
    converter.setOutputDir(dir);
    const auto first = converter.convert();
    CHECK(first.resources.size() == 1);
    if (first.resources.size() != 1) return;
    Shader loaded;
    CHECK(loaded.load(first.resources[0].path));
    CHECK(loaded.getSourceStr().find("vec4(1.0)") != std::string::npos);

    std::ofstream(source) << secondSource;
    const auto second = converter.convert();
    CHECK(second.resources.size() == 1);
    if (second.resources.size() != 1) return;
    CHECK(loaded.load(second.resources[0].path));
    CHECK(loaded.getSourceStr().find("vec4(0.125)") != std::string::npos);
    std::vector<UInt8> actual;
    CHECK(loaded.saveToBinary(actual));
    CHECK(actual.size() == second.resources[0].size);
    CHECK(ayt::storage::Guid::computeFromData(actual.data(), actual.size()) == second.resources[0].guid);

    ShaderData batch;
    batch.name = "shader";
    batch.source = "#version 150\nvoid main() { gl_Position = vec4(2.0); }\n";
    const auto updated = converter.convertAll({batch}, "base");
    CHECK(updated.size() == 1);
    if (updated.size() != 1) return;
    CHECK(loaded.load(updated[0].path));
    CHECK(loaded.getSourceStr() == batch.source);

    const std::string blocked = dir + "/not-a-directory";
    std::ofstream(blocked) << "existing file";
    converter.setOutputDir(blocked);
    CHECK(converter.convert().resources.empty());
    CHECK(converter.convertAll({batch}, "base").empty());
}

TEST_SUITE_END
