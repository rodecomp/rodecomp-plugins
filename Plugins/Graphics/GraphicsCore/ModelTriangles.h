// The triangles of a map model in world space, as the game draws them (C3dNode::Draw composes each node's transform
// with its parents' and the model's). Shared by what needs the map's real geometry: the rain height map and the
// shadow casters.
#ifndef RAGEXE_PLUGIN_GRAPHICSCORE_MODELTRIANGLES_H
#define RAGEXE_PLUGIN_GRAPHICSCORE_MODELTRIANGLES_H

#include "Contents/Models/ModelActor.h"
#include "Contents/Models/ModelNode.h"
#include "Resource/Models/ModelMesh.h"
#include "Utility/Math/Vector3d.h"

#include <algorithm>
#include <vector>

namespace enhanced {
  namespace detail {
    template <class Face>
    void VisitNodeFaces(const C3dNode& node, const matrix& parent, std::vector<vector3d>& points, Face& face) {
      matrix world;
      world.Compose(node.transform, parent);
      if (const ModelMesh* mesh = node.mesh) {
        const float* m = world.values;
        points.resize(static_cast<std::size_t>(std::max(mesh->vertexCount, 0)));
        for (std::size_t i = 0; i < points.size(); ++i) {
          const vector3d& v = mesh->vertices[i];
          points[i].x = v.x * m[0] + v.y * m[3] + v.z * m[6] + m[9];
          points[i].y = v.x * m[1] + v.y * m[4] + v.z * m[7] + m[10];
          points[i].z = v.x * m[2] + v.y * m[5] + v.z * m[8] + m[11];
        }
        for (int i = 0; i < mesh->faceCount; ++i) {
          const std::uint16_t* index = mesh->faces[i].vertices;
          if (index[0] >= points.size() || index[1] >= points.size() || index[2] >= points.size()) continue;
          face(node, i, points[index[0]], points[index[1]], points[index[2]]);
        }
      }
      // `points` is reused by the children: this node's faces are all visited by now.
      for (const C3dNode* child : node.children) {
        if (child) VisitNodeFaces(*child, world, points, face);
      }
    }
  }

  // Calls face(const C3dNode& node, int faceIndex, const vector3d& a, const vector3d& b, const vector3d& c) for every
  // face of `model`, in the pose its nodes have now. `scratch` is working memory, kept by the caller between models.
  template <class Face>
  void VisitModelFaces(C3dActor& model, std::vector<vector3d>& scratch, Face face) {
    if (model.dirty == 1) model.UpdateMatrix();
    if (auto* modern = dynamic_cast<C3dActorV2*>(&model)) {
      for (const C3dNodeV2* root : modern->roots) {
        if (root) detail::VisitNodeFaces(*root, model.transform, scratch, face);
      }
    } else if (auto* legacy = dynamic_cast<C3dActorV1*>(&model)) {
      if (legacy->root) detail::VisitNodeFaces(*legacy->root, model.transform, scratch, face);
    }
  }
}

#endif
