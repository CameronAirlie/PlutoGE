#include <glad/glad.h>
#include "PlutoGE/render/RhiSceneRenderer.h"
#include "PlutoGE/render/RhiOcean.h"
#include "PlutoGE/render/ShaderArtifacts.h"
#include "PlutoGE/render/rhi/opengl/OpenGLDevice.h"
#include "PlutoGE/render/rhi/vulkan/VulkanDevice.h"
#include "PlutoGE/platform/Window.h"
#include "PlutoGE/scene/Scene.h"
#include "PlutoGE/scene/Entity.h"
#include "PlutoGE/scene/components/OceanComponent.h"
#include "PlutoGE/render/Material.h"
#include <iostream>
#include <fstream>
#include <filesystem>
#include <stdexcept>
#include <string_view>
#include <algorithm>
void Check(bool ok,const char *message){if(!ok)throw std::runtime_error(message);}
int main(int argc,char **argv) try
{
    using namespace PlutoGE;
    const bool vulkan=argc>1&&std::string_view(argv[1])=="--vulkan";
    const int resolution=argc>2 ? 512 : 128;
    platform::Window window;
    std::unique_ptr<render::rhi::IRenderDevice> device;
    if(vulkan)device=std::make_unique<render::rhi::vulkan::VulkanDevice>();
    else
    {
        Check(window.Create({.title="Ocean GPU regression",.width=resolution,.height=resolution,.visible=false}),"Window failed");
        Check(window.EnsureOpenGLContextCurrent(true),"OpenGL context failed");
        device=std::make_unique<render::rhi::opengl::OpenGLDevice>();
    }
    render::ShaderArtifactLibrary library(PLUTO_OCEAN_SHADER_DIR);
    render::BasicRendererShaderPackage shaders;
    shaders.vertex=library.Load("BasicLit","vertex");shaders.fragment=library.Load("BasicLit","fragment");
    shaders.instancedVertex=library.Load("BasicLitInstanced","vertex");
    shaders.shadowVertex=library.Load("DirectionalShadow","vertex");
    shaders.shadowFragment=library.Load("DirectionalShadow","fragment");
    shaders.shadowInstancedVertex=library.Load("DirectionalShadowInstanced","vertex");
    shaders.maskedShadowFragment=library.Load("DirectionalShadowMasked","fragment");
    shaders.displayOutput={library.Load("DisplayOutput","vertex"),library.Load("DisplayOutput","fragment")};
    shaders.postProcess[static_cast<unsigned>(render::BasicPostProcessEffectType::Ocean)]={library.Load("Ocean","vertex"),library.Load("Ocean","fragment")};
    shaders.postProcess[static_cast<unsigned>(render::BasicPostProcessEffectType::PhysicalSky)]={library.Load("PhysicalSky","vertex"),library.Load("PhysicalSky","fragment")};
    shaders.postProcess[static_cast<unsigned>(render::BasicPostProcessEffectType::GammaCorrection)]={library.Load("GammaCorrection","vertex"),library.Load("GammaCorrection","fragment")};
    shaders.virtualShadows=library.LoadBasicRendererPackage().virtualShadows;
    shaders.volumetricTrace=library.LoadBasicRendererPackage().volumetricTrace;
    shaders.volumetricComposite=library.LoadBasicRendererPackage().volumetricComposite;
    shaders.postProcess[static_cast<unsigned>(render::BasicPostProcessEffectType::VolumetricFog)]={library.Load("VolumetricFog","vertex"),library.Load("VolumetricFog","fragment")};
    shaders.postProcess[static_cast<unsigned>(render::BasicPostProcessEffectType::VolumetricCloud)]={library.Load("VolumetricCloud","vertex"),library.Load("VolumetricCloud","fragment")};
    render::RhiSceneRenderer renderer;Check(renderer.Initialize(*device,shaders),"Renderer initialization failed");
    scene::Scene scene;
    auto *owner=scene.AddEntity(std::make_unique<scene::Entity>());
    auto *ocean=owner->CreateComponent<scene::OceanComponent>();
    render::BasicLighting lighting;lighting.cameraPosition={0,5,9};lighting.directionalIntensity=2;
    render::CameraData camera{glm::lookAt(lighting.cameraPosition,glm::vec3(0),glm::vec3(0,1,0)),glm::perspective(glm::radians(60.f),1.f,100.f,.1f)};
    std::vector<render::BasicPostProcessEffect> atmosphere;
    std::span<const render::RenderCommand> shadowCasters;
    auto render=[&](std::span<const render::RenderCommand> commands=std::span<const render::RenderCommand>{})
    {
        Check(renderer.Render(resolution,resolution,camera,lighting,commands,shadowCasters, {}, atmosphere, {}, render::PostProcessDebugView::None,true,&scene),"Ocean render failed");
        if(vulkan)return static_cast<render::rhi::vulkan::VulkanDevice &>(*device).ReadTextureRgba8(renderer.GetColorTexture());
        std::vector<std::byte> pixels(resolution*resolution*4);
        glBindTexture(GL_TEXTURE_2D,static_cast<GLuint>(static_cast<render::rhi::opengl::OpenGLDevice &>(*device).GetTextureNativeHandle(renderer.GetColorTexture())));
        glGetTexImage(GL_TEXTURE_2D,0,GL_RGBA,GL_UNSIGNED_BYTE,pixels.data());return pixels;
    };
    // Optional review artifacts, kept out of ordinary regression runs.
    const auto capture=[&](const char *name,const auto &pixels)
    {
        if(argc<3)return;
        const auto path=std::filesystem::path(argv[2])/(std::string(name)+".ppm");
        std::ofstream output(path,std::ios::binary);
        Check(bool(output),"Cannot write ocean review image");
        output<<"P6\n"<<resolution<<" "<<resolution<<"\n255\n";
        for(int y=resolution-1;y>=0;--y)
            for(int x=0;x<resolution;++x)
                output.write(reinterpret_cast<const char*>(pixels.data()+(y*resolution+x)*4),3);
    };
    const auto center=[&](const auto &pixels){return std::array{pixels[((resolution/2)*resolution+resolution/2)*4],pixels[((resolution/2)*resolution+resolution/2)*4+1],pixels[((resolution/2)*resolution+resolution/2)*4+2]};};
    ocean->SetEnabled(false);const auto dry=render();
    ocean->SetEnabled(true);const auto wet=render();Check(center(wet)!=center(dry),"Ocean absent from RHI output");
    // Dense black fog must extinguish the water even when there is no opaque
    // geometry behind it. Drawing the ocean after fog used to replace it.
    render::BasicPostProcessEffect fog{render::BasicPostProcessEffectType::VolumetricFog};
    fog.parameters[0]={0,0,0,10};
    fog.parameters[1]={0,0,100,1};
    fog.parameters[2]={0,0,0,1};
    fog.parameters[3].x=1;
    fog.quality=16;
    atmosphere.push_back(fog);
    const auto fogged=center(render());
    Check(fogged[0]==std::byte{0} && fogged[1]==std::byte{0} && fogged[2]==std::byte{0},"Volumetric fog does not cover ocean");
    // The ocean's auxiliary distance pass must preserve zero-depth sky. Verify
    // the entire physical-sky background, not only the water at the centre.
    render::BasicPostProcessEffect sky{render::BasicPostProcessEffectType::PhysicalSky};
    sky.parameters[0]={0,1,0,1};
    sky.parameters[1]={1,1,1,.1f};
    sky.parameters[2]={0,0,0,.2f};
    sky.parameters[3]={.1f,.1f,.1f,1};
    sky.parameters[4]={10,.5f,0,0};
    const auto skyTestView = camera.view;
    camera.view = glm::lookAt(lighting.cameraPosition, lighting.cameraPosition + glm::vec3(0,0,-1), glm::vec3(0,1,0));
    for (unsigned divisor : {1u,2u,4u})
    {
        fog.volumetricResolutionDivisor=divisor;
        atmosphere={sky,fog};
        const auto skyFogged=render();
        int maximum=0;
        for (std::size_t pixel=0;pixel<skyFogged.size();pixel+=4)
            maximum=std::max(maximum,int(skyFogged[pixel]));
        std::cout << "Sky fog maximum (divisor " << divisor << "): " << maximum << '\n';
        capture("sky-fog",skyFogged);
        Check(maximum<=1,"Ocean distance pass prevents fog from covering physical sky");
    }
    camera.view = skyTestView;
    atmosphere.clear();
    // Fog concentrated below sea level must not be integrated through water.
    fog.parameters[0].w=.01f;
    fog.parameters[1]={10,-3,100,1};
    for(unsigned divisor:{1u,2u,4u})
    {
        fog.volumetricResolutionDivisor=divisor;
        atmosphere={fog};
        const auto aboveWater=center(render());
        for(int channel=0;channel<3;++channel)
            Check(std::abs(std::to_integer<int>(aboveWater[channel])-std::to_integer<int>(center(wet)[channel]))<=2,
                  "Fog below the ocean obscures its surface");
        // Excluded water must leave the original scene depth available to fog.
        ocean->AddArea({{-20,-20},{20,-20},{20,20},{-20,20}});
        const auto masked=center(render());
        ocean->SetEnabled(false);
        Check(center(render())==masked,"Ocean fog depth ignores exclusion mask");
        ocean->SetEnabled(true);ocean->RemoveArea(0);
    }
    // Above the exponential fog layer, raising the camera must not quantize
    // the ocean intersection into alternating fog-density rows.
    {
        const auto savedOcean = ocean->Serialize();
        const auto savedCamera = camera;
        const auto savedLighting = lighting;
        auto flatOcean = savedOcean;
        for (auto &property : flatOcean)
            if (property.name == "WaveAmplitude") property.value = "0";
        ocean->Deserialize(flatOcean);
        lighting.directionalIntensity = 0;
        lighting.ambientIntensity = 1;
        auto altitudeFog = fog;
        altitudeFog.parameters[0] = {1,1,1,.05f};
        altitudeFog.parameters[1] = {.12f,0,80,1};
        altitudeFog.parameters[2] = {0,1,0,1};
        // With flat water and a fixed view direction, surface lighting and
        // integrated fog should converge once the camera is above the layer.
        const auto atHeight = [&](float height, unsigned divisor)
        {
            lighting.cameraPosition = {0,height,0};
            camera.view = glm::lookAt(lighting.cameraPosition,
                lighting.cameraPosition + glm::vec3(0,-1,-1), glm::vec3(0,1,0));
            altitudeFog.volumetricResolutionDivisor = divisor;
            atmosphere = {altitudeFog};
            return render();
        };
        for (unsigned divisor : {1u,2u,4u})
        {
            const auto low = atHeight(100.f, divisor);
            const auto high = atHeight(5000.f, divisor);
            int maximumDifference = 0;
            for (int y=resolution/3; y<resolution*2/3; ++y)
                for (int x=resolution/3; x<resolution*2/3; ++x)
                {
                    const auto pixel = (y*resolution+x)*4;
                    maximumDifference = std::max(maximumDifference,
                        std::abs(int(low[pixel])-int(high[pixel])));
                }
            std::cout << "Ocean fog altitude difference (divisor " << divisor << "): " << maximumDifference << '\n';
            Check(maximumDifference <= 3, "Ocean fog develops altitude-dependent depth quantization bands");
        }
        // An elevated horizontal view straddles the flat height layer. Haze
        // must join both sides without washing out the upper sky.
        camera.view = glm::lookAt(lighting.cameraPosition,
            lighting.cameraPosition + glm::vec3(0,0,-1), glm::vec3(0,1,0));
        lighting.directionalIntensity=4;
        altitudeFog.parameters[2].z=6;
        altitudeFog.parameters[2].w=.92f; // Existing artistic fog caps must not retain the seam.
        atmosphere = {sky, altitudeFog};
        const auto hardHorizon = render();
        capture("horizon-before", hardHorizon);
        const auto horizonJump = [&](const auto &pixels)
        {
            int jump=0;
            for (int x=resolution/4;x<resolution*3/4;++x)
                for (int c=0;c<3;++c)
                    jump=std::max(jump,std::abs(int(pixels[((resolution/2-1)*resolution+x)*4+c])-
                                               int(pixels[((resolution/2)*resolution+x)*4+c])));
            return jump;
        };
        Check(horizonJump(hardHorizon)>20,"Horizon regression did not reproduce the height-fog discontinuity");
        for (unsigned divisor : {1u,2u,4u})
        {
            altitudeFog.volumetricResolutionDivisor=divisor;
            altitudeFog.parameters[3]={1,1,500,2000};
            atmosphere={sky,altitudeFog};
            const auto softened=render();
            std::cout<<"Haze horizon jump (divisor "<<divisor<<"): "<<horizonJump(softened)<<'\n';
            if(divisor==1)capture("horizon-after-full",softened);
            Check(horizonJump(softened)<=3,"Horizon haze leaves a visible sky/ocean seam");
            // Preserve the upper sky away from the band. Distant water below
            // the horizon deliberately receives blue aerial perspective.
            for(int x=resolution/4;x<resolution*3/4;++x)
                for(int y : {resolution/8,resolution*7/8})
                    if(int(hardHorizon[(y*resolution+x)*4])<200)
                    Check(std::abs(int(softened[(y*resolution+x)*4])-int(hardHorizon[(y*resolution+x)*4]))<=3,
                          "Horizon haze washes out sky away from the horizon");
            if(divisor==2)capture("horizon-after",softened);
        }
        ocean->Deserialize(savedOcean);
        camera = savedCamera;
        lighting = savedLighting;
    }
    atmosphere.clear();
    ocean->Update(.8f);const auto waves=render();Check(waves!=wet,"Ocean waves do not animate");
    // Looking down through a cloud layer must composite it over the ocean,
    // while an otherwise identical layer below the water must be occluded.
    render::BasicPostProcessEffect cloud{render::BasicPostProcessEffectType::VolumetricCloud};
    cloud.quality=64u | (4u<<8u);
    cloud.parameters[0]={1,1,1,1};
    cloud.parameters[1]={0,0,0,10};
    cloud.parameters[2]={0,1,0,5};
    cloud.parameters[3]={1,1,1,0};
    cloud.parameters[4]={1,0,1,.08f};
    cloud.parameters[5]={.18f,0,1,0};
    cloud.parameters[6].w=1; // RGB ambient: lanes 4.z, 5.z, 6.w
    for(unsigned divisor:{1u,2u,4u})
    {
        cloud.volumetricResolutionDivisor=divisor;
        cloud.worldToLocal=glm::inverse(glm::scale(glm::translate(glm::mat4(1),glm::vec3(0,2.5f,0)),glm::vec3(200,2,200)));
        atmosphere={cloud};
        const auto above=center(render());
        Check(std::to_integer<int>(above[0])>std::to_integer<int>(center(waves)[0])+20,
              "Ocean hides clouds between camera and water");
        cloud.worldToLocal=glm::inverse(glm::scale(glm::translate(glm::mat4(1),glm::vec3(0,-10,0)),glm::vec3(200,2,200)));
        atmosphere={cloud};
        Check(center(render())==center(waves),"Submerged cloud layer obscures ocean");
        ocean->AddArea({{-20,-20},{20,-20},{20,20},{-20,20}});
        const auto hole=center(render());
        Check(std::to_integer<int>(hole[0])>200,"Ocean mask still clips cloud layer");
        ocean->RemoveArea(0);
    }
    atmosphere.clear();
    ocean->AddArea({{-20,-20},{20,-20},{20,20},{-20,20}});
    Check(center(render())==center(dry),"Ocean exclusion mask ignored");
    auto properties=ocean->Serialize();
    for(auto &p:properties)if(p.name=="InvertAreaMask")p.value="true";
    ocean->Deserialize(properties);Check(center(render())!=center(dry),"Inverted ocean mask ignored");
    owner->SetPosition({100,0,0});Check(center(render())==center(dry),"Ocean mask ignores owner transform");
    owner->SetPosition({0,0,0});owner->SetActive(false);Check(render()==dry,"Inactive ocean still renders");owner->SetActive(true);
    owner->SetScale({0,1,1});Check(render::CollectRhiOceans(scene,lighting).empty(),"Singular ocean transform accepted");owner->SetScale({1,1,1});
    ocean->RemoveArea(0);
    std::unique_ptr<render::Mesh> cube(render::Mesh::Cube());render::Material material({.color={.8f,.2f,.1f,1}});
    render::RenderCommand box;box.mesh=cube.get();box.material=&material;box.model=glm::scale(glm::translate(glm::mat4(1),glm::vec3(0,2,0)),glm::vec3(12,2,12));
    box.previousModel=box.model;box.worldBounds={{0,2,0},10};box.previousWorldBounds=box.worldBounds;
    ocean->SetEnabled(false);const auto foreground=render(std::span(&box,1));
    ocean->SetEnabled(true);Check(center(render(std::span(&box,1)))==center(foreground),"Ocean overlays foreground geometry");
    const auto setOcean=[&](const char *name,const char *value)
    {
        ocean->Deserialize({{name,scene::PropertyType::Float,value}});
    };
    const auto originalSettings=ocean->Serialize();
    setOcean("WindDirection","135");
    Check(render()!=waves,"Wind direction does not alter water");
    setOcean("WaveAmplitude","1.2");setOcean("CrestFoamThreshold","0");
    setOcean("CrestFoamIntensity","0");const auto noWhitecaps=render();
    setOcean("CrestFoamIntensity","5");Check(render()!=noWhitecaps,"Crest whitecaps do not render");
    capture("ocean-whitecaps",render());
    ocean->Deserialize(originalSettings);
    // Put opaque geometry beneath the surface to exercise shallow-water effects.
    auto bottom=box;
    bottom.model=glm::scale(glm::translate(glm::mat4(1),glm::vec3(0,-2,0)),glm::vec3(12,2,12));
    bottom.previousModel=bottom.model;bottom.worldBounds={{0,-2,0},10};bottom.previousWorldBounds=bottom.worldBounds;
    setOcean("CausticsIntensity","0");const auto noCaustics=render(std::span(&bottom,1));
    setOcean("CausticsIntensity","5");Check(render(std::span(&bottom,1))!=noCaustics,"Shallow-water caustics do not render");
    setOcean("FoamIntensity","0");const auto noShoreFoam=render(std::span(&bottom,1));
    setOcean("FoamIntensity","5");setOcean("FoamDistance","5");
    Check(render(std::span(&bottom,1))!=noShoreFoam,"Shore foam does not render");
    capture("ocean-shore",render(std::span(&bottom,1)));
    ocean->Deserialize(originalSettings);
    // Refraction bends the view by the waves' tilt only. Calm water must show the floor and the shoreline where
    // they are; a whole-normal offset drew a shifted copy of the bank inside the water (FlyingDemo shores).
    {
        setOcean("WaveAmplitude","0");setOcean("RippleStrength","0");setOcean("FoamIntensity","0");
        setOcean("CrestFoamIntensity","0");setOcean("CausticsIntensity","0");setOcean("ReflectionStrength","0");
        setOcean("ContactDistance","0");setOcean("MaxVisibilityDepth","10");
        render::Material bankMaterial({.color={.9f,.8f,.2f,1}}), floorMaterial({.color={.1f,.3f,.8f,1}});
        std::array<render::RenderCommand,2> shore{box,box};
        shore[0].material=&bankMaterial;
        shore[0].model=glm::scale(glm::translate(glm::mat4(1),glm::vec3(0,1,-5)),glm::vec3(20,3,2));
        shore[0].worldBounds={{0,1,-5},21};
        shore[1].material=&floorMaterial;
        shore[1].model=glm::scale(glm::translate(glm::mat4(1),glm::vec3(0,-2,0)),glm::vec3(20,1,20));
        shore[1].worldBounds={{0,-2,0},29};
        for(auto &command:shore){command.previousModel=command.model;command.previousWorldBounds=command.worldBounds;}
        setOcean("RefractionStrength","0");const auto straight=render(shore);
        setOcean("RefractionStrength","0.05");const auto refracted=render(shore);
        capture("ocean-calm-refraction",refracted);
        int largest=0;
        for(std::size_t i=0;i<straight.size();++i)
            largest=std::max(largest,std::abs(std::to_integer<int>(straight[i])-std::to_integer<int>(refracted[i])));
        Check(largest<=1,"Calm water refraction shifts the floor and shoreline");
        ocean->Deserialize(originalSettings);
    }
    // A shadow-only overhead caster isolates water lighting from opaque scene pixels.
    lighting.directionalDirection={0,-1,0};
    lighting.ambientIntensity=.1f;
    const auto brightness=[&](const auto &pixels)
    {
        const auto rgb=center(pixels);
        return std::to_integer<int>(rgb[0])+std::to_integer<int>(rgb[1])+std::to_integer<int>(rgb[2]);
    };
    const auto sunlit=render();
    lighting.directionalIntensity=0;
    Check(brightness(render())<brightness(sunlit),"Water scattering ignores sun intensity");
    lighting.ambientIntensity=0;
    Check(brightness(render())<brightness(sunlit),"Water emits light in an unlit scene");
    lighting.directionalIntensity=2;lighting.ambientIntensity=.1f;
    shadowCasters=std::span(&box,1);
    lighting.shadowsEnabled=true;lighting.shadowResolution=512;lighting.shadowDistance=60;
    Check(brightness(render())<brightness(sunlit),"Ocean does not receive caster shadows");
    if(device->GetImmediateContext().SupportsGpuDrivenShadows())
    {
        lighting.shadowMethod=render::ShadowMethod::Virtual;
        // Let budgeted virtual pages settle before comparing visibility.
        for(int frame=0;frame<8;++frame)render();
        Check(renderer.GetTimingStats().virtualShadowsActive,"Virtual ocean test fell back to cascades");
        Check(brightness(render())<brightness(sunlit),"Ocean does not receive virtual shadows");
        lighting.shadowMethod=render::ShadowMethod::Cascaded;
    }
    shadowCasters={};
    Check(brightness(render())>0,"Empty shadow maps black out water");
    lighting.shadowsEnabled=false;
    lighting.physicalSkyEnabled=true;
    lighting.physicalSkyParameters[0]={0,1,0,1};
    lighting.physicalSkyParameters[1]={1,.9f,.7f,1};
    lighting.physicalSkyParameters[2]={.2f,.3f,.5f,.76f};
    lighting.physicalSkyParameters[3]={.1f,.1f,.1f,1};
    lighting.physicalSkyParameters[4]={10,.53f,.1f,0};
    const auto skyLit=render();
    capture("ocean-sky",skyLit);
    ocean->ApplyStylizedSeaPreset();
    Check(render()!=skyLit,"Stylized sea preset has no visible effect");
    if(argc>2)
    {
        const auto oldCamera=camera;const auto oldLighting=lighting;
        lighting.cameraPosition={0,3.5f,15};
        lighting.directionalDirection=glm::normalize(glm::vec3(-.3f,-.45f,.8f));
        lighting.physicalSkyParameters[0]=glm::vec4(-lighting.directionalDirection,1);
        lighting.directionalIntensity=3;
        camera.view=glm::lookAt(lighting.cameraPosition,glm::vec3(0,0,-20),glm::vec3(0,1,0));
        render::BasicPostProcessEffect sky{render::BasicPostProcessEffectType::PhysicalSky};
        sky.parameters=lighting.physicalSkyParameters;atmosphere.push_back(sky);
        atmosphere.push_back(render::BasicPostProcessEffect{render::BasicPostProcessEffectType::GammaCorrection});
        capture("ocean-stylized-sea",render());
        lighting.cameraPosition={0,65,65};
        camera.view=glm::lookAt(lighting.cameraPosition,glm::vec3(0),glm::vec3(0,1,0));
        capture("ocean-distant-sea",render());
        atmosphere.clear();camera=oldCamera;lighting=oldLighting;
    }
    ocean->Deserialize(originalSettings);
    // Distant water seen at a grazing angle packs many wavelengths into each pixel. Unfiltered normals
    // alias into black-and-white speckle (some reflect below the horizon); filtered ones give a smooth
    // sky reflection. The band within ten rows of the image centre is all distant water.
    {
        const auto oldCamera=camera;const auto oldLighting=lighting;
        setOcean("WaveAmplitude","0.35");setOcean("WaveLength","22");setOcean("WaveChoppiness","0.45");
        setOcean("WindSea","0.6");setOcean("RippleStrength","0.002");setOcean("CrestFoamIntensity","0");
        lighting.cameraPosition={0,20,0};lighting.directionalIntensity=2;
        camera.view=glm::lookAt(lighting.cameraPosition,lighting.cameraPosition+glm::vec3(0,-.12f,-1),glm::vec3(0,1,0));
        const auto distant=render();
        capture("ocean-grazing",distant);
        const auto luminance=[&](int x,int y)
        {
            const auto pixel=(y*resolution+x)*4;
            return std::to_integer<int>(distant[pixel])+std::to_integer<int>(distant[pixel+1])+std::to_integer<int>(distant[pixel+2]);
        };
        double difference=0,mean=0;int samples=0;
        for(int y=resolution/2-10;y<resolution/2+10;++y)
            for(int x=resolution/8;x<resolution*7/8;++x)
            {
                difference+=std::abs(luminance(x,y)-luminance(x+1,y))+std::abs(luminance(x,y)-luminance(x,y+1));
                mean+=luminance(x,y);++samples;
            }
        difference/=2.0*samples;mean/=samples;
        std::cout<<"Distant water neighbour difference: "<<difference<<" (mean luminance "<<mean<<")\n";
        Check(mean>30,"Distant water lost its sky reflection");
        Check(difference<mean*.06,"Distant water normals alias into speckle");
        camera=oldCamera;lighting=oldLighting;ocean->Deserialize(originalSettings);
    }
    lighting.physicalSkyExposure=.1f;
    Check(brightness(render())<brightness(skyLit),"Ocean ignores physical sky exposure");
    lighting.physicalSkyEnabled=false;
    lighting.cameraPosition={0,-2,9};camera.view=glm::lookAt(lighting.cameraPosition,glm::vec3(0,-2,0),glm::vec3(0,1,0));
    ocean->SetEnabled(false);const auto belowDry=render();ocean->SetEnabled(true);Check(center(render())!=center(belowDry),"Underwater fading missing");
    const auto underwaterWithoutFog=center(render());
    fog.parameters[0].w=10;fog.parameters[1]={0,0,100,1};
    atmosphere={fog};
    Check(center(render())==underwaterWithoutFog,"Atmospheric fog is applied inside water");
    atmosphere.clear();
    // A floor's color must disappear at the same water-path distance from either side.
    const auto savedCamera=camera;
    const auto savedLighting=lighting;
    setOcean("WaveAmplitude","0");setOcean("FoamIntensity","0");setOcean("CrestFoamIntensity","0");
    setOcean("CausticsIntensity","0");setOcean("RefractionStrength","0");setOcean("MaxVisibilityDepth","10");
    setOcean("Opacity","0");
    lighting.directionalIntensity=0;lighting.ambientIntensity=1;
    render::Material redFloor({.color={1,0,0,1}}), blueFloor({.color={0,0,1,1}});
    const auto floorContrast=[&](bool submerged,float path)
    {
        lighting.cameraPosition={0,submerged ? -.1f : 5.f,0};
        camera.view=glm::lookAt(lighting.cameraPosition,lighting.cameraPosition+glm::vec3(0,-1,0),glm::vec3(0,0,-1));
        auto floor=box;
        float top=-(path+(submerged ? .1f : 0.f));
        floor.model=glm::scale(glm::translate(glm::mat4(1),glm::vec3(0,top-1,0)),glm::vec3(200,2,200));
        floor.previousModel=floor.model;floor.worldBounds={{0,top-1,0},150};floor.previousWorldBounds=floor.worldBounds;
        floor.material=&redFloor;const auto red=center(render(std::span(&floor,1)));
        floor.material=&blueFloor;const auto blue=center(render(std::span(&floor,1)));
        glm::ivec3 contrast;
        for(int channel=0;channel<3;++channel)
            contrast[channel]=std::abs(std::to_integer<int>(red[channel])-std::to_integer<int>(blue[channel]));
        return contrast;
    };
    const auto nearAbove=floorContrast(false,2);
    const auto nearBelow=floorContrast(true,2);
    Check(nearAbove.r+nearAbove.b>10 && nearBelow.r+nearBelow.b>10,"Shallow floors should remain visible");
    Check(glm::all(glm::lessThanEqual(glm::abs(nearAbove-nearBelow),glm::ivec3(3))),"Surface and underwater visibility curves differ");
    for(const char *opacity:{"0","0.15","0.82","1"})
    {
        setOcean("Opacity",opacity);
        Check(floorContrast(false,20)==glm::ivec3(0),"Opacity leaks deep ocean floor through the surface");
        Check(floorContrast(true,20)==glm::ivec3(0),"Deep floor remains visible underwater");
    }
    setOcean("UnderwaterTurbidity","0");setOcean("UnderwaterDepthFalloff","0");
    Check(floorContrast(false,20)==glm::ivec3(0) && floorContrast(true,20)==glm::ivec3(0),"Zero turbidity bypasses maximum visibility");
    camera=savedCamera;lighting=savedLighting;ocean->Deserialize(originalSettings);
    // A visible quay supplies both reflection hits and wall contacts.
    ocean->ApplyHarbourPreset();
    setOcean("WaveAmplitude","0");setOcean("FoamIntensity","0");setOcean("CrestFoamIntensity","0");
    setOcean("ContactDistance","0");setOcean("ReflectionStrength","0");
    lighting.cameraPosition={0,3,9};lighting.physicalSkyEnabled=false;lighting.ambientIntensity=.8f;lighting.directionalIntensity=1;
    camera.view=glm::lookAt(lighting.cameraPosition,glm::vec3(0,0,-3),glm::vec3(0,1,0));
    auto quay=box;
    quay.model=glm::scale(glm::translate(glm::mat4(1),glm::vec3(0,2,-4)),glm::vec3(8,6,2));
    quay.previousModel=quay.model;quay.worldBounds={{0,2,-4},8};quay.previousWorldBounds=quay.worldBounds;
    const auto noBuildingReflection=render(std::span(&quay,1));
    setOcean("ReflectionStrength","1");
    Check(render(std::span(&quay,1))!=noBuildingReflection,"Building reflections do not contribute to water");
    const auto reflectionMiss=render();setOcean("ReflectionStrength","0");
    Check(render()==reflectionMiss,"Missed reflection rays do not preserve sky fallback");
    setOcean("ContactDistance","3");setOcean("ContactDamping","0");setOcean("ContactDarkening","0");setOcean("ContactFoam","0");
    const auto noContact=render(std::span(&quay,1));
    setOcean("ContactDarkening","1");Check(render(std::span(&quay,1))!=noContact,"Wall contact darkening is absent");
    setOcean("ContactDarkening","0");setOcean("ContactFoam","1");
    Check(render(std::span(&quay,1))!=noContact,"Localized wall foam is absent");
    setOcean("ContactFoam","0");setOcean("WaveAmplitude","1");
    const auto undamped=render(std::span(&quay,1));setOcean("ContactDamping","1");
    Check(render(std::span(&quay,1))!=undamped,"Near-wall waves are not damped");
    ocean->ApplyHarbourPreset();
    capture("ocean-harbour",render(std::span(&quay,1)));
    camera=savedCamera;lighting=savedLighting;ocean->Deserialize(originalSettings);
    renderer.Shutdown();
    shaders.postProcess[static_cast<unsigned>(render::BasicPostProcessEffectType::Ocean)]={library.Load("OceanWaveProbe","vertex"),library.Load("OceanWaveProbe","fragment")};
    Check(renderer.Initialize(*device,shaders),"Wave probe initialization failed");
    for(int frame=0;frame<5;++frame)
    {
        ocean->Update(.37f);
        setOcean("WindDirection",frame%2 ? "90" : "-35");
        const auto expected=ocean->SampleLocalSurface({2.3f,-4.1f});
        const glm::vec3 encoded=.5f+.2f*glm::vec3(expected.height,expected.gradient);
        const auto actual=center(render());
        for(int channel=0;channel<3;++channel)
            Check(std::abs(std::to_integer<int>(actual[channel])/255.f-encoded[channel])<.008f,
                  "CPU and GPU ocean heights/slopes disagree");
    }
    renderer.Shutdown();
    shaders.postProcess[static_cast<unsigned>(render::BasicPostProcessEffectType::Ocean)]={library.Load("OceanNoiseProbe","vertex"),library.Load("OceanNoiseProbe","fragment")};
    Check(renderer.Initialize(*device,shaders),"Noise probe initialization failed");
    const auto seams=render();
    int largestSeam=0;
    for(std::size_t pixel=0;pixel<seams.size();pixel+=4)
        for(int channel=0;channel<3;++channel)
            largestSeam=std::max(largestSeam,std::to_integer<int>(seams[pixel+channel]));
    std::cout<<"Largest noise boundary discontinuity: "<<largestSeam<<"/255\n";
    Check(largestSeam<=1,"Ocean/shader-graph noise has cell seams or inconsistent values");
    renderer.Shutdown();
    shaders.postProcess[static_cast<unsigned>(render::BasicPostProcessEffectType::Ocean)]={library.Load("CloudNoiseProbe","vertex"),library.Load("CloudNoiseProbe","fragment")};
    Check(renderer.Initialize(*device,shaders),"Cloud noise probe initialization failed");
    const auto cloudSeams=render();
    largestSeam=0;
    for(std::size_t pixel=0;pixel<cloudSeams.size();pixel+=4)
        for(int channel=0;channel<3;++channel)
            largestSeam=std::max(largestSeam,std::to_integer<int>(cloudSeams[pixel+channel]));
    std::cout<<"Largest cloud noise discontinuity: "<<largestSeam<<"/255\n";
    Check(largestSeam<=1,"Cloud noise has discontinuities at lattice planes");
    renderer.Shutdown();
    std::cout<<(vulkan?"Vulkan":"OpenGL")<<" ocean: surface, animation, masks, transforms, disable, depth occlusion, sun lighting, shadows, physical sky and underwater passed\n";
}
catch(const std::exception &e){std::cerr<<e.what()<<'\n';return 1;}
